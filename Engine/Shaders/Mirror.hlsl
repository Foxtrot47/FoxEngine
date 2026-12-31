// Rear-view and side mirrors: one world-space quad showing a mirror view the
// scene rendered from the reflected eye (SceneRuntime::RenderMirrorViews). The
// quad is a triangle strip (top-left, top-right, bottom-left, bottom-right)
// generated from SV_VertexID. Each pixel finds where the viewer's line of sight
// through it crosses the plane the reflection is computed on (the glass's own
// plane unless the mirror is aimed elsewhere) and samples the mirror view there.
// The glass is usually not the whole rectangle: pixels outside its outline are
// discarded so the body's own bezel shows.
cbuffer MirrorCB : register(b0)
{
    column_major float4x4 ViewProj;
    column_major float4x4 ImageViewProj; // the reflected camera
    float4   Corner[4];     // world position
    float4   Viewer;        // xyz = the viewer's eye
    float4   AimPlane;      // xyz = unit normal, w = plane offset (dot(normal, point on plane))
    float4   Params;        // x = reflectivity, y = outline corner count, zw = half width, height
    float4   Outline[16];   // outline corners (right, up) from the centre, two per entry
};

Texture2D<float4> g_mirror  : register(t0);
SamplerState      g_sampler : register(s0);

struct VSOut
{
    float4 clipPos      : SV_POSITION;
    float3 world        : TEXCOORD0;
    float  reflectivity : TEXCOORD1;
    float2 local        : TEXCOORD2; // position on the glass rectangle (right, up) from the centre
};

VSOut VS_Main(uint id : SV_VertexID)
{
    VSOut o;
    o.clipPos      = mul(float4(Corner[id].xyz, 1.0f), ViewProj);
    o.world        = Corner[id].xyz;
    o.local        = float2((id & 1) ? Params.z : -Params.z, (id < 2) ? Params.w : -Params.w);
    o.reflectivity = Params.x;
    return o;
}

float2 OutlineCorner(uint i)
{
    const float4 pair = Outline[i >> 1];
    return (i & 1) ? pair.zw : pair.xy;
}

// Even-odd crossing test against the outline polygon.
bool InsideOutline(float2 p, uint count)
{
    bool inside = false;
    uint prev = count - 1;
    for (uint i = 0; i < count; prev = i++)
    {
        const float2 a = OutlineCorner(i);
        const float2 b = OutlineCorner(prev);
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x)
            inside = !inside;
    }
    return inside;
}

struct PSOut
{
    float4 color    : SV_TARGET0;
    float4 normal   : SV_TARGET1;  // zero normal: no GTAO from the mirror surface
    float2 velocity : SV_TARGET2;
};

PSOut PS_Main(VSOut input)
{
    const uint outlineCount = (uint)Params.y;
    if (outlineCount >= 3)
        clip(InsideOutline(input.local, outlineCount) ? 1.0f : -1.0f);

    PSOut o;
    const float3 ray = input.world - Viewer.xyz;
    const float  toward = dot(ray, AimPlane.xyz);
    clip(abs(toward) - 1e-6f); // a line of sight along the plane never meets it
    const float3 onPlane = Viewer.xyz + ray * ((AimPlane.w - dot(Viewer.xyz, AimPlane.xyz)) / toward);
    const float4 clip = mul(float4(onPlane, 1.0f), ImageViewProj);
    const float2 uv = float2(0.5f + 0.5f * clip.x / clip.w, 0.5f - 0.5f * clip.y / clip.w);
    // Trilinear through the image's mips: the screen-space footprint picks the level.
    o.color    = float4(g_mirror.Sample(g_sampler, uv).rgb * input.reflectivity, 1.0f);
    o.normal   = float4(0.0f, 0.0f, 0.0f, 0.0f);
    o.velocity = float2(0.0f, 0.0f);
    return o;
}
