// RTAO.hlsl: ray-traced ambient occlusion (Renderer/RTAO.h).
// RTAO_PASS=0: traces cosine-distributed rays and writes what the denoiser reads (Denoiser::Inputs).
// RTAO_PASS=1: contrast and multi-bounce of the (denoised) visibility.
#ifndef RTAO_PASS
#define RTAO_PASS 0
#endif

#if RTAO_PASS == 0
#include "RayScene.hlsli"
#endif
#include "AmbientOcclusion.hlsli"

cbuffer RTAOCB : register(b0)
{
    row_major matrix InvView;
    float4 NDCToView;    // view.xy = z * (uv * NDCToView.xy + NDCToView.zw)
    float2 Size;
    float  ProjC;        // view z = ProjD / (depth - ProjC)
    float  ProjD;
    float  Radius;       // metres; an occluder this far away no longer counts
    float  Power;
    float  BounceAlbedo;
    float  SkyZ;         // Denoiser::k_range
    uint   Samples;      // rays per pixel
    uint   NoiseIndex;
    float  PixelSpread;  // width of a pixel at 1 m
    float  _rtaoPad;
};

#if RTAO_PASS == 0

Texture2D<float>    g_depth     : register(t0);
Texture2D<float4>   g_normal    : register(t1); // view normal * 0.5 + 0.5 (xyz), roughness (w)
RWTexture2D<float>  g_outViewZ  : register(u0);
RWTexture2D<float4> g_outNormal : register(u1);
RWTexture2D<float>  g_outAO     : register(u2);

float3 ViewPosition(int2 pixel)
{
    pixel = clamp(pixel, 0, int2(Size) - 1);
    const float depth = g_depth.Load(int3(pixel, 0));
    const float z = depth >= 1.0f ? SkyZ : ProjD / (depth - ProjC);
    return float3(z * ((float2(pixel) + 0.5f) / Size * NDCToView.xy + NDCToView.zw), z);
}

// The surface's own normal, from the neighbours that lie nearest in depth.
float3 FlatNormal(int2 pixel, float3 p)
{
    const float3 l = p - ViewPosition(pixel - int2(1, 0)), r = ViewPosition(pixel + int2(1, 0)) - p;
    const float3 u = p - ViewPosition(pixel - int2(0, 1)), d = ViewPosition(pixel + int2(0, 1)) - p;
    const float3 x = abs(l.z) < abs(r.z) ? l : r, y = abs(u.z) < abs(d.z) ? u : d;
    const float3 n = cross(x, y);
    return dot(n, p) > 0.0f ? -normalize(n) : normalize(n); // toward the camera
}

float3 PackNormalRoughness(float3 n, float roughness)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    roughness = max(roughness, 0.003f);
    return float3(n.x + n.y, n.y - n.x, n.z < 0.0f ? -roughness : roughness) * 0.5f + 0.5f;
}

// The R2 sequence along the Hilbert curve, in 32-bit fixed point so that it never loses precision.
float2 Noise(uint2 pixel, uint index)
{
    index = HilbertIndex(pixel.x & 63u, pixel.y & 63u) + 288u * index;
    return float2(index * uint2(3242174889u, 2447445414u)) * 2.3283064e-10f;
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
        g_outViewZ[pixel]  = SkyZ;
        g_outNormal[pixel] = 0.5f;
        g_outAO[pixel]     = 1.0f;
        return;
    }
    const float3 normal = normalize(mul(n, (float3x3)InvView));
    const float3 flat   = normalize(mul(FlatNormal(pixel, p), (float3x3)InvView));
    const float3 tangent = normalize(cross(abs(normal.y) < 0.99f ? float3(0, 1, 0) : float3(1, 0, 0), normal));
    const float3 bitangent = cross(normal, tangent);

    RayDesc ray;
    // Off the surface by more than the depth buffer and the triangle disagree.
    ray.Origin = mul(float4(p, 1.0f), InvView).xyz + flat * (0.002f + 0.0015f * p.z);
    ray.TMin = 0.0f;
    ray.TMax = Radius;
    float visibility = 0.0f;
    for (uint i = 0; i < Samples; ++i)
    {
        const float2 u = Noise(id.xy, NoiseIndex * Samples + i);
        const float  phi = 6.28318530718f * u.x, r = sqrt(u.y);
        ray.Direction = normalize(tangent * (r * cos(phi)) + bitangent * (r * sin(phi)) + normal * sqrt(saturate(1.0f - u.y)));
        // A normal map can aim below the surface: mirror those rays up.
        const float below = dot(ray.Direction, flat);
        if (below < 0.0f)
            ray.Direction -= 2.0f * below * flat;
        const RayHit hit = TraceNearest(ray, p.z * PixelSpread, 0.25f);
        visibility += hit.Distance < 0.0f ? 1.0f : saturate(hit.Distance / Radius);
    }
    g_outViewZ[pixel]  = p.z;
    g_outNormal[pixel] = float4(PackNormalRoughness(normal, encoded.w), 0.0f);
    g_outAO[pixel]     = visibility / Samples;
}

#else

Texture2D<float>   g_visibility : register(t0);
Texture2D<float>   g_viewZ      : register(t1);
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
