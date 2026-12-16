// DecalBlit.hlsl: resamples one decal texture into a DecalRenderer array slice
// (full-slice triangle). SourceLod picks the source mip nearest the slice size;
// a normal map keeps only its RG (tangent X/Y).

cbuffer BlitCB : register(b0)
{
    float  SourceLod;
    float  NormalMap;
    float2 _blitPad;
};

Texture2D    g_source  : register(t0);
SamplerState g_sampler : register(s0);

struct VSOut
{
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut VS_Main(uint id : SV_VertexID)
{
    VSOut o;
    o.uv  = float2((id << 1) & 2, id & 2);
    o.pos = float4(o.uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
    return o;
}

float4 PS_Main(VSOut input) : SV_TARGET
{
    float4 c = g_source.SampleLevel(g_sampler, input.uv, SourceLod);
    return NormalMap > 0.5f ? float4(c.rg, 0.0f, 1.0f) : c;
}
