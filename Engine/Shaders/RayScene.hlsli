// The scene for rays (Renderer/RayScene.h): what they hit and the cutout test on the way.
#ifndef FOX_RAY_SCENE_HLSLI
#define FOX_RAY_SCENE_HLSLI

#define MATERIAL_TEXTURE_INDEX(index) NonUniformResourceIndex(index)
#include "Material.hlsli"

// One submesh of one instance. The first three are addresses (low, high) of what the rasteriser reads.
struct RayPart
{
    uint2 Positions;  // 12 bytes per vertex
    uint2 Attributes; // MeshVertexAttrs, 64 bytes per vertex
    uint2 Indices;
    uint  Triangles;  // billboards: two cards with this many each
    uint  Material;   // into g_materials
};
StructuredBuffer<RayPart>       g_rayParts : register(t34);
RaytracingAccelerationStructure g_rayScene : register(t35);

uint64_t RayAddress(uint2 base, uint offset)
{
    return ((uint64_t(base.y) << 32) | uint64_t(base.x)) + uint64_t(offset);
}

uint3 RayTriangle(RayPart part, uint primitive)
{
    let i = (uint*)RayAddress(part.Indices, (primitive % part.Triangles) * 12);
    return uint3(i[0], i[1], i[2]);
}

float3 RayPosition(RayPart part, uint vertex)
{
    let p = (float*)RayAddress(part.Positions, vertex * 12);
    return float3(p[0], p[1], p[2]);
}

// UV set 0..2 of a vertex.
float2 RayTexCoord(RayPart part, uint vertex, uint set)
{
    static const uint offsets[3] = { 12, 44, 52 };
    let p = (float*)RayAddress(part.Attributes, vertex * 64 + offsets[set]);
    return float2(p[0], p[1]);
}

float RayColorAlpha(RayPart part, uint vertex)
{
    return float(*(uint*)RayAddress(part.Attributes, vertex * 64 + 60) >> 24) / 255.0f;
}

float3 Barycentrics(float2 b) { return float3(1.0f - b.x - b.y, b.x, b.y); }

// The alpha test of Basic.hlsl, without its dither. `width`: of the ray's footprint there.
bool RayPassesCutout(uint partIndex, uint primitive, float2 barycentrics, float3x3 toWorld, float3 position, float width)
{
    const RayPart part = g_rayParts[partIndex];
    g_materialIndex = part.Material;
    if (Mat.AlphaCutoff <= 0.0f)
        return true;
    const uint3  v = RayTriangle(part, primitive);
    const float3 b = Barycentrics(barycentrics);
    const float  set = Mat.SlotUVA.x;
    const float4 st = Mat.SlotST[SLOT_ALBEDO];
    float2 size;
    MAT_TEXTURE(TEX_ALBEDO).GetDimensions(size.x, size.y);
    float2 uv;
    float  texels; // per metre
    if (set > 2.5f)
    {
        uv = position.xz;
        texels = 1.0f;
    }
    else
    {
        const uint   s = (uint)(set + 0.5f);
        const float2 a = RayTexCoord(part, v.x, s), ab = RayTexCoord(part, v.y, s) - a, ac = RayTexCoord(part, v.z, s) - a;
        uv = a + ab * b.y + ac * b.z;
        float3 p[3] = { RayPosition(part, v.x), RayPosition(part, v.y), RayPosition(part, v.z) };
        if (Mat.ExtraParams.x > 0.5f) // a billboard's vertices share one point
        {
            p[0] += float3(RayTexCoord(part, v.x, 2), 0.0f);
            p[1] += float3(RayTexCoord(part, v.y, 2), 0.0f);
            p[2] += float3(RayTexCoord(part, v.z, 2), 0.0f);
        }
        const float area = length(cross(mul(toWorld, p[1] - p[0]), mul(toWorld, p[2] - p[0])));
        texels = sqrt(abs(ab.x * ac.y - ab.y * ac.x) / max(area, 1e-12f));
    }
    texels *= sqrt(abs(st.x * st.y) * size.x * size.y);
    float alpha = MAT_TEXTURE(TEX_ALBEDO).SampleLevel(g_sampler, uv * st.xy + st.zw, log2(max(texels * width, 1e-6f))).a;
    if (Mat.TintParams.x > 2.5f)
        alpha *= dot(b, float3(RayColorAlpha(part, v.x), RayColorAlpha(part, v.y), RayColorAlpha(part, v.z)));
    else if (Mat.TintParams.x > 1.5f)
        alpha = 1.0f; // a mask, not opacity
    return alpha >= Mat.AlphaCutoff;
}

struct RayHit
{
    float    Distance; // negative: nothing hit
    uint     Part;     // into g_rayParts
    uint     Primitive;
    float2   Barycentrics;
    float3x4 ToWorld;
};

// The nearest surface. `spread`: how much wider the ray's footprint gets per metre.
RayHit TraceNearest(RayDesc ray, float spread)
{
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(g_rayScene, RAY_FLAG_NONE, 0xFF, ray);
    while (query.Proceed())
    {
        const float t = query.CandidateTriangleRayT();
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            RayPassesCutout(query.CandidateInstanceID() + query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                            query.CandidateTriangleBarycentrics(), (float3x3)query.CandidateObjectToWorld3x4(), ray.Origin + ray.Direction * t, t * spread))
            query.CommitNonOpaqueTriangleHit();
    }
    RayHit hit;
    hit.Distance = -1.0f;
    hit.Part = hit.Primitive = 0;
    hit.Barycentrics = 0.0f;
    hit.ToWorld = float3x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0);
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        hit.Distance     = query.CommittedRayT();
        hit.Part         = query.CommittedInstanceID() + query.CommittedGeometryIndex();
        hit.Primitive    = query.CommittedPrimitiveIndex();
        hit.Barycentrics = query.CommittedTriangleBarycentrics();
        hit.ToWorld      = query.CommittedObjectToWorld3x4();
    }
    return hit;
}

#endif
