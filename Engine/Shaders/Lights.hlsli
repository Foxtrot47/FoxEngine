// The sun, point and spot lights, with their shadow maps.
#ifndef FOX_LIGHTS_HLSLI
#define FOX_LIGHTS_HLSLI

#include "Brdf.hlsli"
#include "Frame.hlsli"
#include "Material.hlsli"

struct PointLight
{
    float3 Position; float Radius;
    float3 Color;    float _pad;
    int4   ShadowTiles0; // faces 0..3 (+X, -X, +Y, -Y), -1 = unshadowed
    int4   ShadowTiles1; // x,y = faces 4..5 (+Z, -Z), zw unused
};
cbuffer PointLightCB : register(b2)
{
    PointLight PointLights[8];
    int        NumPointLights;
    int3       _plpad;
};

struct SpotLightEntry
{
    float3 Position;   float  Range;
    float3 Direction;  float  OuterCos;
    float3 Color;      float  InnerCos;
    float  ShadowBias; int    ShadowTile; float2 _pad;
};

cbuffer SpotLightCB : register(b5)
{
    SpotLightEntry SpotLights[8];
    int NumSpotLights;
    float3 _spotPad;
};

cbuffer CSMCB : register(b6)
{
    row_major matrix CascadeVP[4];
    float4 CascadeSplits;      // view-space far Z for cascades 0..3
    float4 CascadeTexel;       // world-space texel size per cascade
    float4 CascadeDepthScale;  // 1 / ortho Z range per cascade
    float4 CascadeInfo;        // x=invRes, y=fadeStart, z=fadeEnd, w=ditherBlend
};

// Unified Reversed-Z local shadow atlas tile metadata (LocalShadowAtlas::TileGPU).
struct LocalShadowTile
{
    row_major matrix ViewProj;
    float4 UvRect;     // xy = offset, zw = scale in [0, 1] atlas
    float4 ClampedUv;  // xy = min UV, zw = max UV (inset for PCF)
    float4 BiasParams; // x = normalBiasPerDist, y = depthBias, z = invAtlasRes, w = tileRes
};

Texture2DArray                 g_shadowMap          : register(t3);  // CSM cascade array
Texture2D                      g_localShadowAtlas   : register(t5);  // Unified Reversed-Z local shadow atlas
StructuredBuffer<LocalShadowTile> g_localShadowTiles : register(t6); // Local shadow tile metadata
SamplerComparisonState         g_shadowSampler      : register(s1);  // CSM LESS_EQUAL
SamplerComparisonState         g_localShadowSampler : register(s2);  // Local atlas Reversed-Z GREATER_EQUAL

// 8-tap temporal IGN-rotated Vogel disk PCF for one directional shadow cascade.
// Uses isotropic normal-offset + Z-normalized bias (replaces fixed NDC bias and 3x3 grid).
float SampleCascadeVogelPCF(int cascade, float3 worldPos, float3 gN, float NdotLg, float rotAngle)
{
    float normalOffset = CascadeTexel[cascade] * (1.25f * (1.0f - NdotLg) + 0.35f);
    float3 samplePos   = worldPos + gN * normalOffset;

    float4 sc   = mul(float4(samplePos, 1.0f), CascadeVP[cascade]);
    float3 ndc  = sc.xyz / sc.w;
    float2 uv   = float2(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
    float  zBias = (CascadeTexel[cascade] * 0.5f) * CascadeDepthScale[cascade];
    float  dref = ndc.z - zBias;

    if (saturate(uv.x) != uv.x || saturate(uv.y) != uv.y || dref >= 1.0f)
        return 1.0f;
    // Receivers clamped before the near plane stay lit unless occluded at z=0.
    dref = max(dref, 0.0f);

    const float filterRadius = 1.75f * CascadeInfo.x;
    const float goldenAngle  = 2.39996323f;
    float sum = 0.0f;
    [unroll] for (int i = 0; i < 8; ++i)
    {
        float r     = sqrt(((float)i + 0.5f) * 0.125f) * filterRadius;
        float theta = (float)i * goldenAngle + rotAngle;
        float2 off  = float2(cos(theta), sin(theta)) * r;
        sum += g_shadowMap.SampleCmpLevelZero(
            g_shadowSampler, float3(uv + off, (float)cascade), dref);
    }
    return sum * 0.125f;
}

// Selects the cube map face index (0=+X, 1=-X, 2=+Y, 3=-Y, 4=+Z, 5=-Z) for direction v.
int PointShadowFaceIndex(float3 v)
{
    float3 a = abs(v);
    if (a.x >= a.y && a.x >= a.z)
        return (v.x >= 0.0f) ? 0 : 1;
    if (a.y >= a.z)
        return (v.y >= 0.0f) ? 2 : 3;
    return (v.z >= 0.0f) ? 4 : 5;
}

// 6-tap IGN-rotated Vogel disk hardware PCF against the Reversed-Z local shadow atlas.
// Uses distance- and resolution-scaled normal-offset bias and clamps taps inside tile bounds.
float SampleLocalShadowVogelPCF(int tileIdx, float3 worldPos, float3 gN,
                                float3 toLightDir, float distToLight, float rotAngle)
{
    LocalShadowTile tile = g_localShadowTiles[tileIdx];
    float NdotL = saturate(dot(gN, toLightDir));
    float texelWorld = tile.BiasParams.x * distToLight;
    float3 samplePos = worldPos + gN * (texelWorld * (1.25f * (1.0f - NdotL) + 0.35f));

    float4 sc = mul(float4(samplePos, 1.0f), tile.ViewProj);
    if (sc.w <= 1e-5f)
        return 1.0f;
    float3 ndc = sc.xyz / sc.w;
    float2 tileUV = float2(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
    if (saturate(tileUV.x) != tileUV.x || saturate(tileUV.y) != tileUV.y || ndc.z <= 0.0f)
        return 1.0f;

    float2 atlasUV = tile.UvRect.xy + tileUV * tile.UvRect.zw;
    // Depth-proportional Reversed-Z bias: multiplying by (1 + k) scales the world-space
    // bias as O(distance) rather than O(distance^2 / near).
    float dref = saturate(ndc.z * (1.0f + tile.BiasParams.y));

    const float filterRadius = 1.5f * tile.BiasParams.z;
    const float goldenAngle  = 2.39996323f;
    float sum = 0.0f;
    [unroll] for (int i = 0; i < 6; ++i)
    {
        float r     = sqrt(((float)i + 0.5f) / 6.0f) * filterRadius;
        float theta = (float)i * goldenAngle + rotAngle;
        float2 uv   = clamp(atlasUV + float2(cos(theta), sin(theta)) * r,
                            tile.ClampedUv.xy, tile.ClampedUv.zw);
        sum += g_localShadowAtlas.SampleCmpLevelZero(g_localShadowSampler, uv, dref);
    }
    return sum / 6.0f;
}

int PointShadowTileForFace(PointLight pl, int face)
{
    if (face < 2) return (face == 0) ? pl.ShadowTiles0.x : pl.ShadowTiles0.y;
    if (face < 4) return (face == 2) ? pl.ShadowTiles0.z : pl.ShadowTiles0.w;
    return (face == 4) ? pl.ShadowTiles1.x : pl.ShadowTiles1.y;
}

float SamplePointShadowVogelPCF(PointLight pl, float3 worldPos, float3 gN,
                                float3 toLightDir, float distToLight, float rotAngle)
{
    int initFace = PointShadowFaceIndex(worldPos - pl.Position);
    int initTile = PointShadowTileForFace(pl, initFace);
    if (initTile < 0)
        return 1.0f;
    float texelWorld = g_localShadowTiles[initTile].BiasParams.x * distToLight;
    float NdotL      = saturate(dot(gN, toLightDir));
    float3 samplePos = worldPos + gN * (texelWorld * (1.25f * (1.0f - NdotL) + 0.35f));
    int face         = PointShadowFaceIndex(samplePos - pl.Position);
    int tileIdx      = PointShadowTileForFace(pl, face);
    if (tileIdx < 0)
        tileIdx = initTile;
    return SampleLocalShadowVogelPCF(tileIdx, worldPos, gN, toLightDir, distToLight, rotAngle);
}

// How much of the sun reaches a point. pixel seeds the filter's rotation; viewZ picks the cascade.
float SunShadow(float3 worldPos, float3 gN, float3 L, float viewZ, float2 pixel)
{
    float shadow = 1.0f;
    const float NdotLg = dot(gN, L);
    if (Mat.ReceiveShadows <= 0.5f)
        return shadow;
    // Geometric back-faces are self-shadowed (prevents normal-map light leaks).
    if (NdotLg <= 0.0f && Mat.ExtraParams.x <= 0.5f)
        return 0.0f;
    // Stabilized 4-cascade directional shadow with 10% transition blend, far fade,
    // IGN-rotated Vogel disk PCF, and zero-sun early-out.
    if (viewZ < CascadeInfo.z && (Mat.DebugShadow > 0.5f || dot(LightColor, LightColor) > 0.0f))
    {
    int cascade = 3;
    float prevSplit = 0.0f;
    float nextSplit = CascadeSplits.w;
    if (viewZ < CascadeSplits.x)
    {
        cascade   = 0;
        prevSplit = 0.0f;
        nextSplit = CascadeSplits.x;
    }
    else if (viewZ < CascadeSplits.y)
    {
        cascade   = 1;
        prevSplit = CascadeSplits.x;
        nextSplit = CascadeSplits.y;
    }
    else if (viewZ < CascadeSplits.z)
    {
        cascade   = 2;
        prevSplit = CascadeSplits.y;
        nextSplit = CascadeSplits.z;
    }

    // Temporal IGN seed when TAA/FSR is active; static screen-space IGN otherwise.
    float temporalOffset = (CascadeInfo.w > 0.5f) ? (FrameIndex * 5.588238f) : 0.0f;
    float ign      = InterleavedGradientNoise(pixel + temporalOffset);
    float rotAngle = ign * 6.2831853f;
    float NdotLgSat = saturate(NdotLg);

    // 10% transition zone at the far end of cascades 0..2.
    float blendT = 0.0f;
    if (cascade < 3)
    {
        float span       = max(nextSplit - prevSplit, 1e-4f);
        float blendStart = nextSplit - span * 0.10f;
        blendT = saturate((viewZ - blendStart) / (span * 0.10f));
    }

    if (blendT > 0.0f && cascade < 3)
    {
        if (CascadeInfo.w > 0.5f)
        {
            // Under TAA/FSR, IGN-dithered cascade switch gives zero extra shadow taps.
            int pick = (ign < blendT) ? (cascade + 1) : cascade;
            shadow = SampleCascadeVogelPCF(pick, worldPos, gN, NdotLgSat, rotAngle);
        }
        else
        {
            float s0 = SampleCascadeVogelPCF(cascade,     worldPos, gN, NdotLgSat, rotAngle);
            float s1 = SampleCascadeVogelPCF(cascade + 1, worldPos, gN, NdotLgSat, rotAngle);
            shadow = lerp(s0, s1, blendT);
        }
    }
    else
    {
        shadow = SampleCascadeVogelPCF(cascade, worldPos, gN, NdotLgSat, rotAngle);
    }

    // Smooth far fade-out over the last 12% of the shadow range.
    if (viewZ > CascadeInfo.y)
    {
        float fade = smoothstep(CascadeInfo.y, CascadeInfo.z, viewZ);
        shadow = lerp(shadow, 1.0f, fade);
    }
    }
    return shadow;
}

// What the base lobes keep under the clearcoat.
float CoatAttenuation(Surface s, float3 V)
{
    return 1.0f - s.Coat * F_Schlick(max(dot(s.Ng, V), 0.0f), float3(0.04f, 0.04f, 0.04f)).x;
}

// Reflected light per unit of light from L, times NdotL.
float3 EvaluateBrdf(Surface s, float3 V, float3 L)
{
    const float3 base = CookTorrance(s.N, V, L, s.Albedo, s.Roughness, s.Metallic, s.F0);
    if (Mat.Clearcoat.x <= 0.0f)
        return base;
    return base * CoatAttenuation(s, V) + s.Coat * ClearcoatSpecular(s.Ng, V, L, s.CoatRoughness);
}

// Sunlight reflected toward V, before its shadow.
float3 SunLight(Surface s, float3 V, float3 L)
{
    float3 light = LightColor * EvaluateBrdf(s, V, L);
    // Billboard foliage: wrapped (half-Lambert) diffuse stands in for sunlight
    // passing through the leaves, so cards facing away from the sun are not
    // black. Equal to Lambert when the card faces the sun; never below it.
    if (Mat.ExtraParams.x > 0.5f)
    {
        const float wrap = saturate(dot(s.N, L) * 0.5f + 0.5f);
        light += LightColor * s.Albedo * (1.0f - s.Metallic) / PI * (wrap - max(dot(s.N, L), 0.0f));
    }
    return light;
}

// Whether point light i reaches p: the direction and distance to it and what is left of its colour.
bool PointLightAt(int i, float3 p, out float3 L, out float distance, out float atten)
{
    const float3 toL = PointLights[i].Position - p;
    distance = length(toL);
    L = toL / max(distance, 1e-5f);
    atten = 1.0f - (distance / PointLights[i].Radius);
    atten = atten * atten;
    return distance < PointLights[i].Radius && distance > 1e-5f;
}

// The same for a spot light; `cone` fades toward its rim.
bool SpotLightAt(int i, float3 p, out float3 L, out float distance, out float cone, out float atten)
{
    const SpotLightEntry light = SpotLights[i];
    const float3 toL = light.Position - p;
    distance = length(toL);
    L = toL / max(distance, 1e-5f);
    cone = smoothstep(light.OuterCos, light.InnerCos, dot(-L, normalize(light.Direction)));
    atten = 1.0f - (distance / light.Range);
    atten = atten * atten;
    return distance < light.Range && distance > 1e-5f && cone > 0.0f;
}

// Point and spot lights reflected toward V, with their shadows.
float3 LocalLights(Surface s, float3 V, float2 pixel)
{
    float3 color = float3(0.0f, 0.0f, 0.0f);
    const float rotAngle = InterleavedGradientNoise(
        pixel + ((CascadeInfo.w > 0.5f) ? (FrameIndex * 5.588238f) : 0.0f)) * 6.2831853f;

    // Point lights (unified Reversed-Z local shadow atlas, up to all 8 lights)
    for (int i = 0; i < NumPointLights; ++i)
    {
        float3 PL;
        float  d, atten;
        if (!PointLightAt(i, s.WorldPos, PL, d, atten)) continue;
        float ptShadow = 1.0f;
        if (Mat.ReceiveShadows > 0.5f)
        {
            if (dot(s.Ng, PL) <= 0.0f && Mat.ExtraParams.x <= 0.5f)
            {
                ptShadow = (PointLights[i].ShadowTiles0.x >= 0 || PointLights[i].ShadowTiles0.y >= 0 ||
                            PointLights[i].ShadowTiles0.z >= 0 || PointLights[i].ShadowTiles0.w >= 0 ||
                            PointLights[i].ShadowTiles1.x >= 0 || PointLights[i].ShadowTiles1.y >= 0) ? 0.0f : 1.0f;
            }
            else
            {
                ptShadow = SamplePointShadowVogelPCF(
                    PointLights[i], s.WorldPos, s.Ng, PL, d, rotAngle);
            }
        }

        color += ptShadow * atten * PointLights[i].Color * EvaluateBrdf(s, V, PL);
    }

    // Spot lights (unified Reversed-Z local shadow atlas)
    [loop]
    for (int si = 0; si < NumSpotLights; ++si)
    {
        SpotLightEntry sl = SpotLights[si];
        float3 SL;
        float  dist, cone, distAtten;
        if (!SpotLightAt(si, s.WorldPos, SL, dist, cone, distAtten)) continue;

        float spotShadow = 1.0f;
        if (Mat.ReceiveShadows > 0.5f && sl.ShadowTile >= 0)
        {
            if (dot(s.Ng, SL) <= 0.0f && Mat.ExtraParams.x <= 0.5f)
                spotShadow = 0.0f;
            else
                spotShadow = SampleLocalShadowVogelPCF(
                    sl.ShadowTile, s.WorldPos, s.Ng, SL, dist, rotAngle);
        }

        color += spotShadow * cone * distAtten * sl.Color * EvaluateBrdf(s, V, SL);
    }
    return color;
}

#endif
