// Copies one cascade's window out of its cached static depth (CascadedShadowMap). The cache is
// addressed by world texel modulo its size, and spans the whole level in depth; the cascade map
// has its own origin and a tight depth range, sunward casters clamped to 0.
// Without a pixel shader the triangle writes the clear depth to the viewport.

Texture2DArray<float> g_cache : register(t0);

cbuffer ShadowCacheResolveCB : register(b0)
{
    uint2 Origin;     // cache texel of the window's top left corner
    uint  Resolution;
    uint  Slice;
    float DepthScale; // cache depth -> cascade depth
    float DepthOffset;
    float2 Pad;
};

float4 VS_Main(uint id : SV_VertexID) : SV_POSITION
{
    return float4(id == 1 ? 3.0f : -1.0f, id == 2 ? 3.0f : -1.0f, 1.0f, 1.0f);
}

float PS_Main(float4 position : SV_POSITION) : SV_DEPTH
{
    const uint2 texel = ((uint2)position.xy + Origin) % Resolution;
    const float depth = g_cache.Load(int4(texel, Slice, 0));
    return depth >= 1.0f ? 1.0f : saturate(depth * DepthScale + DepthOffset);
}
