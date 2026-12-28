// VolumetricFog.hlsl — single-scattering volumetric fog + directional light shafts.
// Ray-marches from the camera to the reconstructed scene depth, sampling the
// cascaded sun shadow map per step. Output: RGB = in-scattered light, A = transmittance.
// Composited into the HDR buffer as: Final = inScatter + hdr * transmittance.

Texture2D                 g_depth     : register(t0);
Texture2DArray            g_shadow    : register(t1);
Texture2D                 g_sky       : register(t2);
Texture2D                 g_spotShadow: register(t3);
SamplerState              g_point        : register(s0);
SamplerComparisonState    g_shadowCmp    : register(s1);
SamplerState              g_skySampler   : register(s2);
SamplerComparisonState    g_spotShadowCmp: register(s3); // Reversed-Z GREATER_EQUAL for local atlas

// Far sun shadow maps (SceneRuntime binds them at t4, t5 / b8 for this pass).
#define FAR_SUN_NEAR_REG t4
#define FAR_SUN_WIDE_REG t5
#define FAR_SUN_SAMPLER  g_shadowCmp
#include "FarSunShadow.hlsli"

static const float PI = 3.14159265359f;

cbuffer FogCB : register(b0)
{
    row_major matrix InvViewProj;
    row_major matrix View;
    row_major matrix CascadeVP[4];
    float4 CascadeSplits;   // x,y,z,w = far view-Z of cascades 0..3
    float3 CameraPos;   float Density;
    float3 LightDir;    float Anisotropy;       // g (forward scattering)
    float3 LightColor;  float StepCount;
    float3 FogAmbient;  float AmbientIntensity;
    float2 ScreenSize;  float MaxDistance; float ScatterIntensity;
    float  HeightFalloff; float HeightBase; float NoiseStrength; float NoiseScale;
    float  NoiseTime; float NearClearDistance; float DistanceDensity; float ReferenceLuminance; // sunlit white (sun intensity / PI)
    row_major matrix SpotViewProj;
    float3 SpotPosition; float SpotRange;
    float3 SpotDirection; float SpotOuterCos;
    float3 SpotColor; float SpotInnerCos;
    float SpotShadowBias; float SpotVolumetricIntensity; int SpotEnabled; float _pad3;
    float4 SpotAtlasRect; // xy = offset, zw = scale in local shadow atlas
    float PreExposure; float EnvDecode; float2 _pad4; // in-scatter output scale; 1 / sky map storage scale
};

struct VSOutput
{
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOutput VS_Main(float2 pos : POSITION, float2 uv : TEXCOORD0)
{
    VSOutput o;
    o.pos = float4(pos, 0.0f, 1.0f);
    o.uv  = uv;
    return o;
}

// Game-friendly forward scattering. A physically raw HG lobe gets extremely bright
// near the sun and reads as white sheets instead of atmospheric haze.
float PhaseHG(float cosTheta, float g)
{
    float g2 = g * g;
    float denom = 1.0f + g2 - 2.0f * g * cosTheta;
    float hg = (1.0f - g2) / (4.0f * PI * pow(max(denom, 1e-4f), 1.5f));
    float isotropic = 1.0f / (4.0f * PI);
    return min(hg, isotropic * 6.0f);
}

float DistanceFogWeight(float dist, float maxDistance)
{
    float x = saturate(dist / max(maxDistance, 1.0f));
    return smoothstep(0.05f, 0.85f, x);
}

float2 DirToEnvUV(float3 dir)
{
    dir = normalize(dir);
    if (dot(dir.xz, dir.xz) < 1e-6f)
        dir.x = 1e-3f;
    return float2(atan2(dir.z, dir.x) * (0.5f / PI) + 0.5f,
                  0.5f - asin(clamp(dir.y, -1.0f, 1.0f)) / PI);
}

float3 SampleSkyAmbient(float3 rayDir)
{
    float w, h, mips;
    g_sky.GetDimensions(0, w, h, mips);
    float mip = max(mips - 1.0f, 0.0f);

    float3 upColor = g_sky.SampleLevel(g_skySampler, DirToEnvUV(float3(0.0f, 1.0f, 0.0f)), mip).rgb;
    float3 rayColor = g_sky.SampleLevel(g_skySampler, DirToEnvUV(rayDir), mip).rgb;
    float horizon = 1.0f - abs(normalize(rayDir).y);
    return max(lerp(upColor, rayColor, 0.35f + 0.35f * horizon), 0.0f);
}

// Interleaved gradient noise — per-pixel dither to break ray-march banding.
float IGN(float2 p)
{
    return frac(52.9829189f * frac(dot(p, float2(0.06711056f, 0.00583715f))));
}

float Hash13(float3 p)
{
    p = frac(p * 0.1031f);
    p += dot(p, p.yzx + 33.33f);
    return frac((p.x + p.y) * p.z);
}

float ValueNoise(float3 p)
{
    float3 i = floor(p);
    float3 f = frac(p);
    f = f * f * (3.0f - 2.0f * f);

    float n000 = Hash13(i + float3(0, 0, 0));
    float n100 = Hash13(i + float3(1, 0, 0));
    float n010 = Hash13(i + float3(0, 1, 0));
    float n110 = Hash13(i + float3(1, 1, 0));
    float n001 = Hash13(i + float3(0, 0, 1));
    float n101 = Hash13(i + float3(1, 0, 1));
    float n011 = Hash13(i + float3(0, 1, 1));
    float n111 = Hash13(i + float3(1, 1, 1));

    float nx00 = lerp(n000, n100, f.x);
    float nx10 = lerp(n010, n110, f.x);
    float nx01 = lerp(n001, n101, f.x);
    float nx11 = lerp(n011, n111, f.x);
    float nxy0 = lerp(nx00, nx10, f.y);
    float nxy1 = lerp(nx01, nx11, f.y);
    return lerp(nxy0, nxy1, f.z);
}

float FogNoise(float3 worldPos)
{
    if (NoiseStrength <= 0.001f || NoiseScale <= 0.0001f)
        return 1.0f;

    float3 baseP = worldPos * NoiseScale;
    float3 wind = float3(0.82f, 0.0f, -0.57f);

    // Broad advected fog banks plus a faster curling layer. This keeps the
    // pattern anchored in world space while making the volume visibly breathe.
    float3 p0 = baseP * 0.55f + wind * (NoiseTime * 0.38f) + float3(0.0f, sin(NoiseTime * 0.19f) * 0.18f, 0.0f);
    float3 p1 = baseP * 1.35f + wind.zxy * (NoiseTime * 0.74f) + 19.7f;
    float3 p2 = baseP * 3.70f + float3(-NoiseTime * 1.25f, NoiseTime * 0.22f, NoiseTime * 0.86f) - 7.1f;

    float n = ValueNoise(p0) * 0.50f + ValueNoise(p1) * 0.34f + ValueNoise(p2) * 0.16f;

    float groundFog = saturate(1.0f - max(worldPos.y - HeightBase, 0.0f) * max(HeightFalloff, 0.015f) * 18.0f);
    float rolling = smoothstep(0.34f, 0.88f, ValueNoise(baseP * float3(0.85f, 0.28f, 0.85f) + wind * (NoiseTime * 0.62f) + 41.3f));
    float contrast = smoothstep(0.16f, 0.90f, n + rolling * groundFog * 0.22f);
    float densityMod = lerp(0.28f, 1.82f, contrast);
    return lerp(1.0f, densityMod, saturate(NoiseStrength));
}

// Reconstruct world position from screen UV + non-linear depth.
float3 WorldPosFromDepth(float2 uv, float depth)
{
    float4 ndc = float4(uv * 2.0f - 1.0f, depth, 1.0f);
    ndc.y = -ndc.y;
    float4 wp = mul(ndc, InvViewProj);
    return wp.xyz / wp.w;
}

// Samples one explicit cascade's shadow map at a world-space point.
// Returns (visibility, valid). Invalid lookups are not treated as lit; the
// caller can try another cascade or conservatively suppress sun in-scatter.
float2 SampleCascade(int cascade, float3 worldPos)
{
    float4 sc = mul(float4(worldPos, 1.0f), CascadeVP[cascade]);
    if (abs(sc.w) < 1e-5f)
        return float2(0.0f, 0.0f);

    float3 ndc  = sc.xyz / sc.w;
    float2 uv   = float2(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
    float  dref = ndc.z;

    if (saturate(uv.x) != uv.x || saturate(uv.y) != uv.y || dref <= 0.0f || dref >= 1.0f)
        return float2(0.0f, 0.0f);

    // Single tap: the ray march integrates dozens of dithered samples, so
    // per-step PCF softening is redundant and was the dominant fog cost.
    float visibility = g_shadow.SampleCmpLevelZero(
        g_shadowCmp, float3(uv, (float)cascade), dref);

    return float2(visibility, 1.0f);
}

// Sun visibility from the cascaded shadow map at a world-space point.
// Volumetric samples must be conservative: an invalid cascade lookup should not
// inject light, otherwise shafts appear through occluders at cascade edges.
float SampleSunVisibility(float3 worldPos)
{
    float viewZ = mul(float4(worldPos, 1.0f), View).z;

    int cascade = 3;
    if (viewZ < CascadeSplits.x)      cascade = 0;
    else if (viewZ < CascadeSplits.y) cascade = 1;
    else if (viewZ < CascadeSplits.z) cascade = 2;

    float2 result = SampleCascade(cascade, worldPos);
    if (result.y > 0.5f)
        return result.x;

    [unroll] for (int c = 0; c < 4; ++c)
    {
        if (c == cascade) continue;
        result = SampleCascade(c, worldPos);
        if (result.y > 0.5f)
            return result.x;
    }

    // Outside every cascade: the far maps when the level has them.
    return FarSunShadowEnabled() ? FarSunShadowTap(worldPos) : 0.0f;
}
float SampleSpotVisibility(float3 worldPos)
{
    if (SpotAtlasRect.z <= 0.0f || SpotAtlasRect.w <= 0.0f)
        return 1.0f;

    float4 sc = mul(float4(worldPos, 1.0f), SpotViewProj);
    if (abs(sc.w) < 1e-5f)
        return 0.0f;

    float3 ndc = sc.xyz / sc.w;
    float2 uv = float2(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
    float dref = ndc.z;

    if (saturate(uv.x) != uv.x || saturate(uv.y) != uv.y || dref <= 0.0f || dref >= 1.0f)
        return 0.0f;

    float2 atlasUV = SpotAtlasRect.xy + uv * SpotAtlasRect.zw;
    // Depth-proportional Reversed-Z single tap against the local shadow atlas.
    float visibility = g_spotShadow.SampleCmpLevelZero(
        g_spotShadowCmp, atlasUV, saturate(dref * (1.0f + SpotShadowBias * 4.0f)));

    return visibility;
}

float3 SampleSpotScattering(float3 worldPos, float3 rayDir)
{
    if (SpotEnabled == 0 || SpotVolumetricIntensity <= 0.001f)
        return float3(0, 0, 0);

    float3 lightToSample = worldPos - SpotPosition;
    float dist = length(lightToSample);
    if (dist <= 1e-4f || dist >= SpotRange)
        return float3(0, 0, 0);

    float3 lightDir = lightToSample / dist;
    float coneCos = dot(lightDir, normalize(SpotDirection));
    float cone = smoothstep(SpotOuterCos, SpotInnerCos, coneCos);
    if (cone <= 0.001f)
        return float3(0, 0, 0);

    // Same inverse-square falloff and range window as Basic.hlsl.
    float rangeFrac  = dist / SpotRange;
    float window     = saturate(1.0f - rangeFrac * rangeFrac * rangeFrac * rangeFrac);
    float rangeAtten = window * window / max(dist * dist, 0.01f);

    float vis = SampleSpotVisibility(worldPos);
    float phase = PhaseHG(dot(normalize(SpotPosition - worldPos), rayDir), Anisotropy);
    return SpotColor * (phase * SpotVolumetricIntensity) * cone * rangeAtten * vis;
}

float4 PS_Main(VSOutput input) : SV_TARGET
{
    float rawDepth = g_depth.SampleLevel(g_point, input.uv, 0).r;

    // Ray from camera through this pixel.
    float3 worldPos = WorldPosFromDepth(input.uv, min(rawDepth, 0.999999f));
    float3 toFrag   = worldPos - CameraPos;
    float  sceneDist = length(toFrag);
    float3 rayDir    = (sceneDist > 1e-5f) ? toFrag / sceneDist : float3(0, 0, 1);

    // Sky pixels: march the full distance.
    float marchDist = (rawDepth >= 1.0f) ? MaxDistance : min(sceneDist, MaxDistance);

    int   steps    = max((int)StepCount, 1);
    float stepLen  = marchDist / (float)steps;
    float dither   = IGN(input.pos.xy);

    float cosTheta   = dot(LightDir, rayDir);
    float rawPhase   = PhaseHG(cosTheta, Anisotropy);
    // Softly compress the forward Mie peak so low-sun shafts do not blow out into
    // noisy neon walls on dark silhouettes.
    float phase      = rawPhase / (1.0f + 0.6f * rawPhase);
    // Fade direct sun shafts cleanly as the sun dips to/below the horizon.
    float sunHorizon = smoothstep(-0.01f, 0.14f, LightDir.y);

    // Ground fog ambient in the filtered sky irradiance (luminance + directional sky tint).
    // Linear in the sky's radiance, capped at 0.8 * ReferenceLuminance for a bright day sky:
    // the fog stays in scene radiance units and keeps the same proportion to the ambient-lit
    // scene at every time of day and sun intensity. (A curve that saturates by day but stays
    // linear at night left moonlit fog several times brighter than the moonlit city, so night
    // read as a hazy day.)
    float3 skyColor   = SampleSkyAmbient(rayDir) * EnvDecode;
    float  skyLum     = max(dot(skyColor, float3(0.2126f, 0.7152f, 0.0722f)), 0.0f);
    float  refLum     = max(ReferenceLuminance, 1e-6f);
    float  ambLight   = min(skyLum / (0.6f * refLum), 1.0f) * (0.8f * refLum);
    float3 skyTint    = (skyLum > 1e-9f) ? (skyColor / skyLum) : float3(1.0f, 1.0f, 1.0f);
    float3 skyAmbient = FogAmbient * lerp(float3(1.0f, 1.0f, 1.0f), skyTint, 0.65f) * ambLight;

    float3 inScatter    = float3(0, 0, 0);
    float  transmittance = 1.0f;

    float3 pos = CameraPos + rayDir * (dither * stepLen);
    float marchOffset = dither * stepLen;

    [loop]
    for (int i = 0; i < steps; ++i)
    {
        // Height-based density falloff (optional).
        float heightAtten = exp(-max(pos.y - HeightBase, 0.0f) * HeightFalloff);
        float d = Density * heightAtten * FogNoise(pos);
        float stepOptical = d * stepLen;

        float dist = marchOffset + (float)i * stepLen;
        float farFog = DistanceFogWeight(dist, MaxDistance);
        float vis = SampleSunVisibility(pos);

        // Aerial-perspective density ramp: fog fades to zero within NearClearDistance
        // (genuinely clear right at the camera), reaches full base density at
        // NearClearDistance, then grows further toward (1 + DistanceDensity)x out
        // to MaxDistance. Exponential far-growth (not smoothstep) so density builds
        // up quickly past the clear zone instead of easing in.
        float nearFade = smoothstep(0.0f, max(NearClearDistance, 0.001f), dist);
        float distT = saturate((dist - NearClearDistance) / max(MaxDistance - NearClearDistance, 1e-3f));
        float farBoost = 1.0f + DistanceDensity * (1.0f - exp(-4.0f * distT));
        float distMult = nearFade * farBoost;
        stepOptical *= distMult;

        float3 ambientFog = skyAmbient * AmbientIntensity * lerp(0.65f, 1.35f, farFog);
        float shaftMask = smoothstep(0.15f, 0.95f, vis);
        float shaftFade = saturate(1.0f - farFog * 0.35f);
        float3 sunShaft = LightColor * (phase * ScatterIntensity * sunHorizon) * shaftMask * shaftFade;
        float3 spotShaft = SampleSpotScattering(pos, rayDir);
        float3 lit = ambientFog + sunShaft + spotShaft;

        // Energy-conserving analytic step integration (prevents blowout at high step optical depth).
        float stepT = exp(-stepOptical);
        inScatter += transmittance * lit * (1.0f - stepT);
        transmittance *= stepT;

        pos += rayDir * stepLen;

        if (transmittance < 0.003f) break;
    }

    return float4(inScatter * PreExposure, transmittance);
}
