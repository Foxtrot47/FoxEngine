// Light from the environment: global image-based lighting and box-projected reflection probes.
#ifndef FOX_ENVIRONMENT_HLSLI
#define FOX_ENVIRONMENT_HLSLI

#include "Brdf.hlsli"
#include "Equirect.hlsli"
#include "Frame.hlsli"
#include "GlobalIllumination.hlsli"

// Box-projected reflection probes (ReflectionProbes): GGX-prefiltered equirect slices.
cbuffer ReflectionProbeCB : register(b9)
{
    float4 ProbeCenter[8];
    float4 ProbeExtents[8];  // xyz half extents, w blendDistance
    float4 ProbeInfo;        // x count, y mip count, z radiance scale (sky now / at capture)
};

Texture2D                      g_irradiance         : register(t4);
Texture2DArray                 g_probeIrradiance    : register(t8);  // local diffuse irradiance per probe
Texture2D                      g_prefilteredEnv     : register(t10);
Texture2D                      g_brdfLut            : register(t11);
Texture2D                      g_planarReflection   : register(t12);
Texture2DArray                 g_reflectionProbes   : register(t28);
SamplerState                   g_envSampler         : register(s4);  // equirect maps: U wraps, V clamps

cbuffer PlanarReflectionCB : register(b7)
{
    row_major matrix ReflectionViewProj;
    float PlaneY;
    float PlanarStrength;
    float PlanarEnabled;
    float ClipEnabled;
};

// How much of a lobe the light probes serve: only rough ones are wide enough for them.
float ProbeSpecular(float roughness) { return smoothstep(0.3f, 0.6f, roughness); }

// The ray-traced light probes around a surface, for SpecularLight and DiffuseIBL. They know what blocks the sky.
ProbeLight SurfaceProbes(float3 N, float3 V, float3 worldPos, float roughness)
{
    // Where a GGX lobe gathers most of its light: the rougher, the closer to the normal (Lagarde and de Rousiers 2014).
    const float a = roughness * roughness;
    const float3 toward = normalize(lerp(N, reflect(-V, N), (1.0f - a) * (sqrt(1.0f - a) + a)));
    return SampleGlobalIllumination(worldPos, N, toward, ProbeSpecular(roughness) > 0.0f);
}

// Environment specular for reflection direction R at worldPos: probes whose box contains
// the pixel are sampled with a box-projected (parallax-corrected) direction and weighted by
// saturate(distance inside the box / blendDistance); weights above 1 are normalised and
// the remainder (1 - sum) comes from the global prefiltered map.
float3 SampleSpecularEnv(float3 R, float3 worldPos, float roughness, ProbeLight probes)
{
    float envW, envH, envMips;
    g_prefilteredEnv.GetDimensions(0, envW, envH, envMips);
    float3 envColor = g_prefilteredEnv.SampleLevel(
        g_envSampler, DirectionToEquirect(R), roughness * (envMips - 1.0f)).rgb * EnvDecode;
    const float3 globalColor = envColor;

    int probeCount = (int)ProbeInfo.x;
    if (probeCount > 0)
    {
        float3 probeSum  = 0.0f;
        float  weightSum = 0.0f;
        float  probeLod  = roughness * (ProbeInfo.y - 1.0f);
        float3 safeR     = float3(abs(R.x) > 1e-6f ? R.x : 1e-6f,
                                  abs(R.y) > 1e-6f ? R.y : 1e-6f,
                                  abs(R.z) > 1e-6f ? R.z : 1e-6f);
        [loop] for (int p = 0; p < probeCount; ++p)
        {
            float3 center  = ProbeCenter[p].xyz;
            float3 extents = ProbeExtents[p].xyz;
            float3 inside  = extents - abs(worldPos - center);
            float  margin  = min(inside.x, min(inside.y, inside.z));
            if (margin <= 0.0f)
                continue;
            float w = saturate(margin / max(ProbeExtents[p].w, 1e-3f));
            // Ray from worldPos along R to the probe box, then the direction from its centre.
            float3 tA   = (center + extents - worldPos) / safeR;
            float3 tB   = (center - extents - worldPos) / safeR;
            float3 tFar = max(tA, tB);
            float  t    = min(tFar.x, min(tFar.y, tFar.z));
            float3 dir  = worldPos + R * t - center;
            probeSum  += w * g_reflectionProbes.SampleLevel(
                g_envSampler, float3(DirectionToEquirect(dir), (float)p), probeLod).rgb;
            weightSum += w;
        }
        if (weightSum > 1.0f)
        {
            probeSum /= weightSum;
            weightSum = 1.0f;
        }
        envColor = probeSum * ProbeInfo.z + (1.0f - weightSum) * envColor;
    }
    const float wide = ProbeSpecular(roughness);
    if (wide > 0.0f && probes.Cover > 0.0f && IBLIntensity > 0.0f)
    {
        const float3 tint = globalColor / max(dot(globalColor, float3(0.2126f, 0.7152f, 0.0722f)), 1e-8f) - 1.0f;
        const float3 light = max(probes.Specular.rgb + tint * (probes.Specular.a * (1.0f - saturate(DiffuseIBLSaturation))), 0.0f);
        envColor = lerp(envColor, light / IBLIntensity, probes.Cover * wide);
    }
    if (PlanarEnabled > 0.5f)
    {
        float4 reflectedClip = mul(float4(worldPos, 1.0f), ReflectionViewProj);
        float2 reflectedUV = float2(reflectedClip.x / reflectedClip.w * 0.5f + 0.5f,
                                    -reflectedClip.y / reflectedClip.w * 0.5f + 0.5f);
        float2 edge = smoothstep(0.0f, 0.04f, reflectedUV) *
                      (1.0f - smoothstep(0.96f, 1.0f, reflectedUV));
        float confidence = edge.x * edge.y * saturate(PlanarStrength);
        float planarW, planarH, planarMips;
        g_planarReflection.GetDimensions(0, planarW, planarH, planarMips);
        // Rendered this frame, already pre-exposed.
        float3 planar = g_planarReflection.SampleLevel(
            g_clampSampler, reflectedUV, roughness * (planarMips - 1.0f)).rgb / max(PreExposure, 1e-8f);
        envColor = lerp(envColor, planar, confidence);
    }
    return envColor;
}

// Global irradiance blended with probe irradiance slices, weighted like the specular probes.
float3 SampleDiffuseEnv(float3 N, float3 worldPos)
{
    float2 uv = DirectionToEquirect(N);
    float3 irradiance = g_irradiance.SampleLevel(g_envSampler, uv, 0).rgb * EnvDecode;

    int probeCount = (int)ProbeInfo.x;
    if (probeCount > 0)
    {
        float3 probeSum  = 0.0f;
        float  weightSum = 0.0f;
        [loop] for (int p = 0; p < probeCount; ++p)
        {
            float3 center  = ProbeCenter[p].xyz;
            float3 extents = ProbeExtents[p].xyz;
            float3 inside  = extents - abs(worldPos - center);
            float  margin  = min(inside.x, min(inside.y, inside.z));
            if (margin <= 0.0f)
                continue;
            float w = saturate(margin / max(ProbeExtents[p].w, 1e-3f));
            probeSum  += w * g_probeIrradiance.SampleLevel(
                g_envSampler, float3(uv, (float)p), 0).rgb;
            weightSum += w;
        }
        if (weightSum > 1.0f)
        {
            probeSum /= weightSum;
            weightSum = 1.0f;
        }
        irradiance = probeSum * ProbeInfo.z + (1.0f - weightSum) * irradiance;
    }
    return irradiance;
}

// Diffuse ambient: the ray-traced light probes, and beyond them global + local probe cosine-convolved irradiance.
float3 DiffuseIBL(float3 N, float3 V, float3 worldPos, float3 albedo, float roughness, float metallic, float3 F0, ProbeLight probes)
{
    float NdotV = max(dot(N, V), 0.0f);
    float3 F    = F_SchlickRoughness(NdotV, F0, roughness);
    float3 kD   = (1.0f - F) * (1.0f - metallic);

    float3 irradiance = SampleDiffuseEnv(N, worldPos);
    float irradianceLuma = dot(irradiance, float3(0.2126f, 0.7152f, 0.0722f));
    irradiance = lerp(irradianceLuma.xxx, irradiance, saturate(DiffuseIBLSaturation));
    irradiance *= IBLIntensity;
    if (probes.Cover > 0.0f)
        irradiance = lerp(irradiance, probes.Diffuse.rgb, probes.Cover);
    return kD * irradiance * albedo;
}

// How much of evenly bright surroundings a lobe reflects: the BRDF half of the split-sum approximation.
float3 SpecularWeight(float3 N, float3 V, float roughness, float3 F0)
{
    float2 brdf = g_brdfLut.SampleLevel(g_clampSampler, float2(max(dot(N, V), 0.0f), 1.0f - roughness), 0).rg;
    return F0 * brdf.x + brdf.y;
}

// Light a lobe receives: prefiltered env at roughness-scaled LOD.
float3 SpecularLight(float3 N, float3 V, float3 worldPos, float roughness, ProbeLight probes)
{
    return SampleSpecularEnv(reflect(-V, N), worldPos, roughness, probes) * IBLIntensity;
}

float3 IBL(float3 N, float3 V, float3 worldPos, float3 albedo,
           float roughness, float metallic, float3 F0)
{
    const ProbeLight probes = SurfaceProbes(N, V, worldPos, roughness);
    return DiffuseIBL(N, V, worldPos, albedo, roughness, metallic, F0, probes) +
           SpecularLight(N, V, worldPos, roughness, probes) * SpecularWeight(N, V, roughness, F0);
}

float3 ClearcoatIBL(float3 Nv, float3 V, float3 worldPos, float coatRough)
{
    return SpecularLight(Nv, V, worldPos, coatRough, SurfaceProbes(Nv, V, worldPos, coatRough)) * SpecularWeight(Nv, V, coatRough, 0.04f);
}

#endif
