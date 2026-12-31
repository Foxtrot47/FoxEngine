// The scene for rays (Renderer/RayScene.h): what they hit and the cutout test on the way.
#ifndef FOX_RAY_SCENE_HLSLI
#define FOX_RAY_SCENE_HLSLI

// Before anything else that includes Material.hlsli.
static float g_rayWidth; // of the ray's footprint where it hit
#define MATERIAL_TEXTURE_INDEX(index) NonUniformResourceIndex(index)
#define SAMPLE_MATERIAL(slot, uv, density) MAT_TEXTURE(slot).SampleLevel(g_sampler, uv, RayLod(Mat.Textures[slot], density))
float RayLod(uint texture, float density);
#include "Billboard.hlsli"
#include "Material.hlsli"

float RayLod(uint texture, float density)
{
    float2 size;
    g_textures[NonUniformResourceIndex(texture)].GetDimensions(size.x, size.y);
    return log2(max(density * sqrt(size.x * size.y) * g_rayWidth, 1e-6f));
}

// One submesh of one instance. The first three are addresses (low, high) of what the rasteriser reads.
struct RayPart
{
    uint2 Positions;  // 12 bytes per vertex
    uint2 Attributes; // MeshVertexAttrs, 64 bytes per vertex
    uint2 Indices;
    uint  Triangles;  // billboards: two cards with this many each
    uint  Material;   // into g_materials
    uint2 DecalMask;  // InstanceData::DecalMask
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

float3 RayVector(RayPart part, uint vertex, uint offset)
{
    let p = (float*)RayAddress(part.Attributes, vertex * 64 + offset);
    return float3(p[0], p[1], p[2]);
}

float4 RayColor(RayPart part, uint vertex)
{
    const uint c = *(uint*)RayAddress(part.Attributes, vertex * 64 + 60);
    return float4(c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF, c >> 24) / 255.0f;
}

float3 Barycentrics(float2 b) { return float3(1.0f - b.x - b.y, b.x, b.y); }

// Twice the area of a triangle in the world.
float RayTriangleArea(RayPart part, uint3 v, float3x3 toWorld)
{
    float3 p[3] = { RayPosition(part, v.x), RayPosition(part, v.y), RayPosition(part, v.z) };
    if (Mat.ExtraParams.x > 0.5f) // a billboard's vertices share one point
    {
        p[0] += float3(RayTexCoord(part, v.x, 2), 0.0f);
        p[1] += float3(RayTexCoord(part, v.y, 2), 0.0f);
        p[2] += float3(RayTexCoord(part, v.z, 2), 0.0f);
    }
    return length(cross(mul(toWorld, p[1] - p[0]), mul(toWorld, p[2] - p[0])));
}

// A texture coordinate at a hit, and how far it moves per metre.
float2 RayInterpolateTexCoord(RayPart part, uint3 v, uint set, float3 b, float area, out float density)
{
    const float2 a = RayTexCoord(part, v.x, set), ab = RayTexCoord(part, v.y, set) - a, ac = RayTexCoord(part, v.z, set) - a;
    density = sqrt(abs(ab.x * ac.y - ab.y * ac.x) / max(area, 1e-12f));
    return a + ab * b.y + ac * b.z;
}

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
    float2 uv = position.xz;
    float  density = 1.0f;
    if (set <= 2.5f)
        uv = RayInterpolateTexCoord(part, v, (uint)(set + 0.5f), b, RayTriangleArea(part, v, toWorld), density);
    g_rayWidth = width;
    float alpha = SAMPLE_MATERIAL(TEX_ALBEDO, uv * st.xy + st.zw, ScaledDensity(density, st.xy)).a;
    if (Mat.TintParams.x > 2.5f)
        alpha *= dot(b, float3(RayColor(part, v.x).a, RayColor(part, v.y).a, RayColor(part, v.z).a));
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
    float    Width;    // of the ray's footprint
};

// RayInstance::mask bits.
static const uint RAY_VISIBLE = 1; // every instance
static const uint RAY_SHADOW = 2;  // those that cast shadows

// The nearest surface. The ray's footprint starts `width` wide and grows by `spread` per metre.
RayHit TraceNearest(RayDesc ray, float width, float spread)
{
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(g_rayScene, RAY_FLAG_NONE, RAY_VISIBLE, ray);
    while (query.Proceed())
    {
        const float t = query.CandidateTriangleRayT();
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            RayPassesCutout(query.CandidateInstanceID() + query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                            query.CandidateTriangleBarycentrics(), (float3x3)query.CandidateObjectToWorld3x4(), ray.Origin + ray.Direction * t, width + t * spread))
            query.CommitNonOpaqueTriangleHit();
    }
    RayHit hit;
    hit.Distance = -1.0f;
    hit.Width = 0.0f;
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
        hit.Width        = width + hit.Distance * spread;
    }
    return hit;
}

// Whether nothing that casts shadows lies on the ray. Leaves the selected material alone.
bool TraceVisible(RayDesc ray, float width)
{
    const uint material = g_materialIndex; // the cutout test selects others
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    query.TraceRayInline(g_rayScene, RAY_FLAG_NONE, RAY_SHADOW, ray);
    while (query.Proceed())
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            RayPassesCutout(query.CandidateInstanceID() + query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                            query.CandidateTriangleBarycentrics(), (float3x3)query.CandidateObjectToWorld3x4(),
                            ray.Origin + ray.Direction * query.CandidateTriangleRayT(), width))
            query.CommitNonOpaqueTriangleHit();
    g_materialIndex = material;
    return query.CommittedStatus() == COMMITTED_NOTHING;
}

// What Basic.hlsl's pixel shader starts from, for EvaluateSurface; selects the hit's material and
// decals. `flat`: the triangle's normal on the side the ray came from.
SurfaceInput HitSurfaceInput(RayHit hit, RayDesc ray, out float3 flat)
{
    const RayPart part = g_rayParts[hit.Part];
    g_materialIndex = part.Material;
    g_decalMask     = part.DecalMask;
    g_rayWidth      = hit.Width;
    const uint3    v = RayTriangle(part, hit.Primitive);
    const float3   b = Barycentrics(hit.Barycentrics);
    const float3x3 toWorld = (float3x3)hit.ToWorld;
    const float    area = RayTriangleArea(part, v, toWorld);
    SurfaceInput i;
    i.WorldPos  = ray.Origin + ray.Direction * hit.Distance;
    i.TexCoord  = RayInterpolateTexCoord(part, v, 0, b, area, i.Density.x);
    i.TexCoord1 = RayInterpolateTexCoord(part, v, 1, b, area, i.Density.y);
    i.TexCoord2 = RayInterpolateTexCoord(part, v, 2, b, area, i.Density.z);
    i.Color     = RayColor(part, v.x) * b.x + RayColor(part, v.y) * b.y + RayColor(part, v.z) * b.z;
    // A square footprint across the ray.
    const float3 side = normalize(cross(ray.Direction, abs(ray.Direction.y) < 0.9f ? float3(0, 1, 0) : float3(1, 0, 0)));
    i.dPdx = side * hit.Width;
    i.dPdy = cross(ray.Direction, side) * hit.Width;
    i.FaceSign = 1.0f;
    if (Mat.ExtraParams.x > 0.5f) // Basic.hlsl VS_Main, for a card that faces the ray
    {
        const BillboardFrame frame = BillboardFacing(-ray.Direction);
        const bool   firstCard = hit.Primitive < part.Triangles;
        i.CardBase = i.WorldPos - mul(toWorld, float3(firstCard ? i.TexCoord2.x : 0.0f, i.TexCoord2.y,
                                                      firstCard ? 0.0f : i.TexCoord2.x));
        i.T = frame.right;
        i.B = float3(0.0f, 1.0f, 0.0f);
        i.N = 0.0f;
        for (uint corner = 0; corner < 3; ++corner)
        {
            const float2 offset = RayTexCoord(part, v[corner], 2);
            i.N += b[corner] * normalize(frame.f + 0.6f * (frame.right * sign(offset.x) +
                                                          float3(0.0f, offset.y > 0.0f ? 1.0f : -1.0f, 0.0f)));
        }
        // Which of the two cards (Mesh::Upload).
        flat = normalize(mul(toWorld, firstCard ? float3(0, 0, 1) : float3(1, 0, 0)));
        if (dot(flat, ray.Direction) > 0.0f)
            flat = -flat;
        return i;
    }
    i.CardBase = i.WorldPos;
#define RAY_VECTOR(m, offset) normalize(mul(m, RayVector(part, v.x, offset))) * b.x + \
                              normalize(mul(m, RayVector(part, v.y, offset))) * b.y + \
                              normalize(mul(m, RayVector(part, v.z, offset))) * b.z
    const float3x3 normals = NormalMatrix(toWorld);
    i.N = RAY_VECTOR(normals, 0);
    i.T = RAY_VECTOR(toWorld, 20);
    i.B = RAY_VECTOR(toWorld, 32);
#undef RAY_VECTOR
    const float3 a = RayPosition(part, v.x);
    flat = normalize(cross(mul(toWorld, RayPosition(part, v.y) - a), mul(toWorld, RayPosition(part, v.z) - a)));
    // The vertex normals say which side is the front.
    if (dot(flat, i.N) < 0.0f)
        flat = -flat;
    if (dot(flat, ray.Direction) > 0.0f)
    {
        flat = -flat;
        i.FaceSign = -1.0f;
    }
    return i;
}

Surface EvaluateHit(SurfaceInput i) { return EvaluateSurface(i, Mat.TerrainParams.x > 0.0f); }

#endif
