// FarSunShadow.hlsli — cached sun shadow of the level's meshes past the cascades
// (FarSunShadow.cpp): a fine map around the camera and a coarse one over the whole level.
// Includers define FAR_SUN_NEAR_REG, FAR_SUN_WIDE_REG and FAR_SUN_SAMPLER (a LESS_EQUAL
// comparison sampler with a lit border) before including.

cbuffer FarSunShadowCB : register(b8)
{
    row_major matrix FarSunVP[2]; // near, wide
    float4 FarSunParams[2];       // 1 / resolution, texel (m), 1 / depth range, enabled
};

Texture2D g_farSunNear : register(FAR_SUN_NEAR_REG);
Texture2D g_farSunWide : register(FAR_SUN_WIDE_REG);

bool FarSunShadowEnabled()
{
    return FarSunParams[1].w > 0.5f;
}

float FarSunCompare(int map, float2 uv, float depth)
{
    return map == 0 ? g_farSunNear.SampleCmpLevelZero(FAR_SUN_SAMPLER, uv, depth)
                    : g_farSunWide.SampleCmpLevelZero(FAR_SUN_SAMPLER, uv, depth);
}

// xy = uv, z = depth of a world position in one map.
float3 FarSunProject(int map, float3 worldPos)
{
    const float3 ndc = mul(float4(worldPos, 1.0f), FarSunVP[map]).xyz;
    return float3(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f, ndc.z);
}

// The near map where it reaches, dithered into the wide one over its outer 10%.
int FarSunSelect(float3 worldPos, float dither)
{
    if (FarSunParams[0].w < 0.5f)
        return 1;
    const float2 edge = abs(FarSunProject(0, worldPos).xy * 2.0f - 1.0f);
    return max(edge.x, edge.y) < 0.98f - 0.1f * dither ? 0 : 1;
}

// 0 shadowed .. 1 lit: the cascades' 8-tap rotated Vogel PCF and receiver bias.
float FarSunShadowPCF(float3 worldPos, float3 n, float NdotL, float dither)
{
    const int    map    = FarSunSelect(worldPos, dither);
    const float4 params = FarSunParams[map];
    const float3 p      = FarSunProject(map, worldPos + n * (params.y * (1.25f * (1.0f - NdotL) + 0.35f)));
    const float  depth  = saturate(p.z - 0.5f * params.y * params.z);
    float sum = 0.0f;
    [unroll] for (int i = 0; i < 8; ++i)
    {
        const float r     = sqrt((i + 0.5f) * 0.125f) * 1.75f * params.x;
        const float theta = i * 2.39996323f + dither * 6.2831853f;
        sum += FarSunCompare(map, p.xy + float2(cos(theta), sin(theta)) * r, depth);
    }
    return sum * 0.125f;
}

// One tap for volumetric samples.
float FarSunShadowTap(float3 worldPos)
{
    const int    map = FarSunSelect(worldPos, 0.0f);
    const float3 p   = FarSunProject(map, worldPos);
    return FarSunCompare(map, p.xy, saturate(p.z));
}
