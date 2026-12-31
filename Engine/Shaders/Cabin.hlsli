// The vehicle cabin in view (CabinOcclusion): distance to its shell, windows open.
#ifndef FOX_CABIN_HLSLI
#define FOX_CABIN_HLSLI

#include "GlobalIllumination.hlsli" // g_clampSampler

cbuffer CabinCB : register(b11)
{
    row_major matrix WorldToCabin; // world -> volume uvw; all zero without a cabin
    float CabinRange;              // m at the texel value 1
    float3 _cabinPad;
};

Texture2DArray<float> g_cabinDistance : register(t20); // one slice per step along w

// Light bounced around the cabin, which the sky's irradiance alone lacks: matched to the
// shaded roof, pillars and shell of reference cockpits in daylight.
static const float CABIN_FILL       = 2.0f;
static const float CABIN_REFLECTION = 0.2f; // of a surface that reflects no window

float SampleCabinDistance(float3 uvw)
{
    uint width, height, slices;
    g_cabinDistance.GetDimensions(width, height, slices);
    const float slice = clamp(uvw.z * slices - 0.5f, 0.0f, slices - 1.0f);
    const float lower = floor(slice);
    const float a = g_cabinDistance.SampleLevel(g_clampSampler, float3(uvw.xy, lower), 0);
    const float b = g_cabinDistance.SampleLevel(g_clampSampler, float3(uvw.xy, min(lower + 1.0f, slices - 1.0f)), 0);
    return lerp(a, b, slice - lower) * CabinRange;
}

// Share of a cone of light from outside the cabin that reaches the point through
// the windows: a march through the shell's distance field. 1 outside the volume.
float CabinVisibility(float3 origin, float3 dir, float coneTan)
{
    float visibility = 1.0f;
    float t = 0.08f;
    [loop] for (int i = 0; i < 14; ++i)
    {
        const float3 uvw = mul(float4(origin + dir * t, 1.0f), WorldToCabin).xyz;
        if (any(uvw <= 0.0f) || any(uvw >= 1.0f))
            break;
        const float d = SampleCabinDistance(uvw);
        // Half a voxel of slack: the shell is thinner than the grid.
        visibility = min(visibility, saturate((d - 0.025f) / (coneTan * t)));
        if (visibility < 0.01f)
            break;
        t += max(d, 0.04f);
    }
    return visibility;
}

// How much of the surroundings a lobe along R reflects from inside the cabin.
float CabinReflection(float3 worldPos, float3 N, float3 R, float roughness)
{
    return lerp(CABIN_REFLECTION, 1.0f, CabinVisibility(worldPos + N * 0.04f, R, lerp(0.15f, 0.8f, roughness)));
}

#endif
