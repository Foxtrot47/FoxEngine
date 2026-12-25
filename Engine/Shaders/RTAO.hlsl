// RTAO.hlsl: ray-traced ambient occlusion (Renderer/RTAO.h).
// RTAO_PASS=0: traces cosine-distributed rays and writes what the denoiser reads (Denoiser::Inputs).
// RTAO_PASS=1: contrast and multi-bounce of the (denoised) visibility.
#ifndef RTAO_PASS
#define RTAO_PASS 0
#endif

#if RTAO_PASS == 0
#include "RayScene.hlsli"
#define DENOISER_GUIDES
#endif
#include "DenoiserInput.hlsli"
#define Radius       Params.x // metres; an occluder this far away no longer counts
#define Power        Params.y
#define BounceAlbedo Params.z

#if RTAO_PASS == 0

RWTexture2D<float> g_outAO : register(u2);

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
        g_outAO[id.xy] = 1.0f;
        return;
    }
    const float3 flat   = normalize(mul(FlatNormal(pixel, p), (float3x3)InvView));
    const float3 tangent = normalize(cross(abs(normal.y) < 0.99f ? float3(0, 1, 0) : float3(1, 0, 0), normal));
    const float3 bitangent = cross(normal, tangent);

    RayDesc ray;
    ray.Origin = RayStart(p, flat);
    ray.TMin = 0.0f;
    ray.TMax = Radius;
    float visibility = 0.0f;
    for (uint i = 0; i < Samples; ++i)
    {
        const float2 u = PixelNoise(uint2(pixel), NoiseIndex * Samples + i);
        const float  phi = 6.28318530718f * u.x, r = sqrt(u.y);
        ray.Direction = normalize(tangent * (r * cos(phi)) + bitangent * (r * sin(phi)) + normal * sqrt(saturate(1.0f - u.y)));
        // A normal map can aim below the surface: mirror those rays up.
        const float below = dot(ray.Direction, flat);
        if (below < 0.0f)
            ray.Direction -= 2.0f * below * flat;
        const RayHit hit = TraceNearest(ray, p.z * PixelSpread, 0.25f);
        visibility += hit.Distance < 0.0f ? 1.0f : saturate(hit.Distance / Radius);
    }
    g_outAO[id.xy] = visibility / Samples;
}

#else

Texture2D<float>   g_visibility : register(t2);
Texture2D<float>   g_viewZ      : register(t3);
RWTexture2D<float> g_out        : register(u0);

[numthreads(8, 8, 1)]
void CS_Main(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(Size)))
        return;
    float ao = 1.0f; // the denoiser leaves the sky undefined
    if (g_viewZ.Load(int3(id.xy, 0)) < SkyZ)
    {
        ao = pow(saturate(g_visibility.Load(int3(id.xy, 0))), Power);
        if (BounceAlbedo > 0.0f)
            ao = MultiBounce(ao, BounceAlbedo);
    }
    g_out[id.xy] = ao;
}

#endif
