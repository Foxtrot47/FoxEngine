// VolumetricFogUpsample.hlsl — depth-aware upsample of the half-resolution
// volumetric fog buffer to full resolution.
//
// The fog march runs at half resolution for performance. A naive bilinear
// upsample bleeds fog across depth discontinuities (haloing around pillars and
// silhouettes), so each full-res pixel re-weights the four nearest low-res fog
// texels by how closely their scene depth matches the full-res depth here.
// Output keeps the fog encoding (RGB = in-scatter, A = transmittance) and is
// composited into the HDR buffer by the caller's blend state.

Texture2D    g_fog   : register(t0); // half-res fog
Texture2D    g_depth : register(t1); // full-res scene depth

cbuffer UpsampleCB : register(b0)
{
    float2 LowResSize;
    float2 _pad;
};

#include "Fullscreen.hlsli"
#include "FogDepth.hlsli"

float4 PS_Main(VSOutput input) : SV_TARGET
{
    float zFull = g_depth.Load(int3(input.pos.xy, 0)).r;

    // Locate the 2x2 low-res neighbourhood around this pixel.
    float2 p    = input.uv * LowResSize - 0.5f;
    float2 base = floor(p);
    float2 f    = p - base;

    const int2  lowResSize = int2(LowResSize);
    const int2  offsets[4] = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };
    const float bilinear[4] = {
        (1.0f - f.x) * (1.0f - f.y), f.x * (1.0f - f.y),
        (1.0f - f.x) * f.y,          f.x * f.y
    };

    float4 result = float4(0, 0, 0, 0);
    float  total  = 0.0f;

    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        int2 texel = clamp(int2(base) + offsets[i], 0, lowResSize - 1);

        // Taps on the far side of a silhouette get a large depth mismatch and
        // drop out of the blend.
        float zi = FogDepth(g_depth, texel, lowResSize);
        float w  = bilinear[i] / (1e-5f + abs(zFull - zi));

        result += g_fog.Load(int3(texel, 0)) * w;
        total  += w;
    }

    return result / max(total, 1e-5f);
}
