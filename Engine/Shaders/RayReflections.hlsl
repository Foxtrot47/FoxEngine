// RayReflections.hlsl: what smooth surfaces reflect, by rays (Renderer/RayReflections.h). Writes what the
// denoiser reads: radiance arriving along the reflection, not yet weighted by the material, times
// RayReflectionExposure (RayReflections::Exposure).
#include "HitShading.hlsli"
#define DENOISER_GUIDES
#include "DenoiserInput.hlsli"
#include "Sampling.hlsli"
#define MaxRoughness  Params.x
#define ExposureScale Params.y // RayReflectionExposure / PreExposure

RWTexture2D<float4> g_outRadiance : register(u2);

float Luminance(float3 c) { return dot(c, float3(0.2126f, 0.7152f, 0.0722f)); }

// REBLUR's units: YCoCg, and the hit distance squeezed into 0..2 by depth and roughness.
float4 PackRadiance(float3 c, float distance, float viewZ, float roughness)
{
    const float curve = (1.0f - exp2(-200.0f * roughness * roughness)) * sqrt(saturate(roughness));
    const float scale = (3.0f + 0.1f * viewZ) * lerp(20.0f, 1.0f, curve);
    return float4(dot(c, float3(0.25f, 0.5f, 0.25f)), dot(c, float3(0.5f, 0.0f, -0.5f)), dot(c, float3(-0.25f, 0.5f, -0.25f)),
                  2.0f * distance / (distance + scale));
}

[numthreads(8, 8, 1)]
void CS_Main(uint3 id : SV_DispatchThreadID)
{
    int2 pixel;
    if (!TracedPixel(int2(id.xy), pixel))
        return;
    float3 p, normal;
    float  roughness;
    if (!WriteGuide(pixel, p, normal, roughness))
    {
        g_outRadiance[id.xy] = 0.0f;
        return;
    }
    const float3 flat = normalize(mul(FlatNormal(pixel, p), (float3x3)InvView));
    const float3 V = -normalize(mul(p, (float3x3)InvView));
    if (dot(normal, V) < 0.02f)
        normal = normalize(normal + V * (0.02f - dot(normal, V)));

    const float3 world = mul(float4(p, 1.0f), InvView).xyz;
    if (roughness >= MaxRoughness) // only there for the denoiser to look at from smoother neighbours
    {
        const float3 env = SampleSpecularEnv(reflect(-V, normal), world, roughness, SurfaceProbes(normal, V, world, roughness)) * IBLIntensity;
        g_outRadiance[id.xy] = PackRadiance(min(env * PreExposure, 250.0f) * ExposureScale, 50.0f, p.z, roughness);
        return;
    }
    const float3x3 frame = Basis(normal);
    RayDesc ray;
    ray.Origin = RayStart(p, flat);
    ray.TMin   = 0.0f;
    ray.TMax   = 1e5f;
    float3 sum = 0.0f;
    float  distance = 0.0f;
    for (uint i = 0; i < Samples; ++i)
    {
        const float3 h = SampleHalfVector(mul(frame, V), roughness * roughness, PixelNoise(uint2(pixel), NoiseIndex * Samples + i));
        ray.Direction = reflect(-V, mul(h, frame));
        const float below = dot(ray.Direction, flat);
        if (below < 0.0f)
            ray.Direction = normalize(ray.Direction - 2.0f * below * flat);
        // A rough surface's rays stand for a cone, so their hits may use coarse mips.
        const RayHit hit = TraceNearest(ray, p.z * PixelSpread, PixelSpread + roughness * roughness);
        const float3 radiance = hit.Distance < 0.0f ? GlobalSky(ray.Direction) * IBLIntensity : ShadeHit(hit, ray, float2(pixel));
        // The bound keeps a lamp hit by one ray in a hundred from flashing.
        const float3 exposed = all(isfinite(radiance)) ? radiance * PreExposure : 0.0f;
        const float  peak = max(exposed.r, max(exposed.g, exposed.b));
        sum += exposed * min(1.0f, 50.0f / max(peak, 1e-6f));
        distance += hit.Distance < 0.0f ? 1000.0f : hit.Distance;
    }
    g_outRadiance[id.xy] = PackRadiance(sum * (ExposureScale / Samples), distance / Samples, p.z, roughness);
}
