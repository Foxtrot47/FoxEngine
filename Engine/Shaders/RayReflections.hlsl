// RayReflections.hlsl: what smooth surfaces reflect, by rays (Renderer/RayReflections.h). Writes what the
// denoiser reads: pre-exposed radiance arriving along the reflection, not yet weighted by the material.
#include "RayScene.hlsli"
#include "Environment.hlsli"
#include "Lights.hlsli"
#include "DenoiserInput.hlsli"
#include "Sampling.hlsli"
#define MaxRoughness Params.x

RWTexture2D<float>  g_outViewZ    : register(u0);
RWTexture2D<float4> g_outNormal   : register(u1);
RWTexture2D<float4> g_outRadiance : register(u2);

float Luminance(float3 c) { return dot(c, float3(0.2126f, 0.7152f, 0.0722f)); }

// Light that leaves the hit toward the ray's origin.
float3 ShadeHit(RayHit hit, RayDesc ray, float2 pixel)
{
    float3 flat;
    const SurfaceInput point = HitSurfaceInput(hit, ray, flat);
    Surface s = EvaluateHit(point);
    const float3 V = -ray.Direction, L = normalize(LightDir);
    if (dot(s.N, V) < 0.02f) // a normal map can turn the surface away from the ray that sees it
        s.N = normalize(s.N + V * (0.02f - dot(s.N, V)));

    float3 color = IBL(s.N, V, s.WorldPos, s.Albedo, s.Roughness, s.Metallic, s.F0);
    if (Mat.Clearcoat.x > 0.0f)
        color = color * CoatAttenuation(s, V) + s.Coat * ClearcoatIBL(s.Ng, V, s.WorldPos, s.CoatRoughness);
    color *= SurfaceOcclusion(point);

    // The cascades only cover what the camera sees, so the sun needs a ray; the atlas covers every side of its lights.
    if (dot(LightColor, LightColor) > 0.0f)
    {
        const bool billboard = Mat.ExtraParams.x > 0.5f;
        RayDesc shadow;
        shadow.Origin    = s.WorldPos + flat * ((dot(flat, L) >= 0.0f ? 1.0f : -1.0f) * (0.001f + 0.0002f * hit.Distance));
        shadow.Direction = L;
        shadow.TMin      = 0.0f;
        shadow.TMax      = 1e5f;
        if (Mat.ReceiveShadows <= 0.5f || (billboard || dot(flat, L) > 0.0f) && TraceVisible(shadow, hit.Width))
            color += SunLight(s, V, L);
    }
    color += LocalLights(s, V, pixel);

    const float overRef = PreExposure / max(SelfLitRefExposure, 1e-8f);
    const float selfLit = overRef > 1.0f ? pow(overRef, saturate(Mat.ExtraParams.y) - 1.0f) : 1.0f;
    return color + SurfaceEmission(point) * (Mat.EmissiveIntensity * selfLit);
}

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
    const int2 pixel = int2(id.xy);
    if (any(pixel >= int2(Size)))
        return;
    const float3 p = ViewPosition(pixel);
    const float4 encoded = g_normal.Load(int3(pixel, 0));
    float3 n;
    if (p.z >= SkyZ || !DecodeNormal(encoded, n))
    {
        g_outViewZ[pixel]    = SkyZ;
        g_outNormal[pixel]   = 0.5f;
        g_outRadiance[pixel] = 0.0f;
        return;
    }
    const float  roughness = encoded.w;
    const float3 flat = normalize(mul(FlatNormal(pixel, p), (float3x3)InvView));
    const float3 V = -normalize(mul(p, (float3x3)InvView));
    float3 normal = normalize(mul(n, (float3x3)InvView));
    g_outViewZ[pixel]  = p.z;
    g_outNormal[pixel] = PackNormalRoughness(normal, roughness);
    if (dot(normal, V) < 0.02f)
        normal = normalize(normal + V * (0.02f - dot(normal, V)));

    const float3 world = mul(float4(p, 1.0f), InvView).xyz;
    if (roughness >= MaxRoughness) // only there for the denoiser to look at from smoother neighbours
    {
        const float3 env = SampleSpecularEnv(reflect(-V, normal), world, roughness) * IBLIntensity;
        g_outRadiance[pixel] = PackRadiance(min(env * PreExposure, 250.0f), 50.0f, p.z, roughness);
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
        const float3 h = SampleHalfVector(mul(frame, V), roughness * roughness, PixelNoise(id.xy, NoiseIndex * Samples + i));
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
    g_outRadiance[pixel] = PackRadiance(sum / Samples, distance / Samples, p.z, roughness);
}
