// DecalBlit.hlsl: resamples one decal texture into a DecalRenderer array slice
// (full-slice quad). SourceLod picks the source mip nearest the slice size;
// a normal map keeps only its RG (tangent X/Y).

cbuffer BlitCB : register(b0)
{
    float  SourceLod;
    float  NormalMap;
    float2 _blitPad;
};

Texture2D    g_source  : register(t0);
SamplerState g_sampler : register(s0);

#include "Fullscreen.hlsli"

float4 PS_Main(VSOutput input) : SV_TARGET
{
    float4 c = g_source.SampleLevel(g_sampler, input.uv, SourceLod);
    return NormalMap > 0.5f ? float4(c.rg, 0.0f, 1.0f) : c;
}
