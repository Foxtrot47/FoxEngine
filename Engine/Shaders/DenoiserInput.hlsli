// What the passes that trace from the prepass and feed the Denoiser share.
#ifndef FOX_DENOISER_INPUT_HLSLI
#define FOX_DENOISER_INPUT_HLSLI

#include "AmbientOcclusion.hlsli"

cbuffer PrepassCB : register(b0) // Renderer/PrepassRays.h
{
    row_major matrix InvView;
    float4 NDCToView;    // view.xy = z * (uv * NDCToView.xy + NDCToView.zw)
    float2 Size;
    float  ProjC;        // view z = ProjD / (depth - ProjC)
    float  ProjD;
    float  SkyZ;         // Denoiser::k_range
    float  PixelSpread;  // width of a pixel at 1 m
    uint   Samples;      // rays per pixel
    uint   NoiseIndex;
    float4 Params;       // of the pass
    uint   HalfRate;     // 1: every other pixel is traced, the others the next frame
};

Texture2D<float>  g_depth  : register(t0);
Texture2D<float4> g_normal : register(t1); // view normal * 0.5 + 0.5 (xyz), roughness (w)

float3 ViewPosition(int2 pixel)
{
    pixel = clamp(pixel, 0, int2(Size) - 1);
    const float depth = g_depth.Load(int3(pixel, 0));
    const float z = depth >= 1.0f ? SkyZ : ProjD / (depth - ProjC);
    return float3(z * ((float2(pixel) + 0.5f) / Size * NDCToView.xy + NDCToView.zw), z);
}

// The surface's own normal in view space, from the neighbours that lie nearest in depth. At the border only
// the inner one exists.
float3 FlatNormal(int2 pixel, float3 p)
{
    const float3 l = p - ViewPosition(pixel - int2(1, 0)), r = ViewPosition(pixel + int2(1, 0)) - p;
    const float3 u = p - ViewPosition(pixel - int2(0, 1)), d = ViewPosition(pixel + int2(0, 1)) - p;
    const bool2 first = pixel == 0, last = pixel == int2(Size) - 1;
    const float3 x = last.x || (!first.x && abs(l.z) < abs(r.z)) ? l : r;
    const float3 y = last.y || (!first.y && abs(u.z) < abs(d.z)) ? u : d;
    const float3 n = cross(x, y);
    return dot(n, p) > 0.0f ? -normalize(n) : normalize(n); // toward the camera
}

// Off the surface by more than the depth buffer and the triangle disagree.
float3 RayStart(float3 viewPosition, float3 flatWorld)
{
    return mul(float4(viewPosition, 1.0f), InvView).xyz + flatWorld * (0.002f + 0.0015f * viewPosition.z);
}

// Denoiser::Inputs::normalRoughness.
float4 PackNormalRoughness(float3 n, float roughness)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    roughness = max(roughness, 0.003f);
    return float4(float3(n.x + n.y, n.y - n.x, n.z < 0.0f ? -roughness : roughness) * 0.5f + 0.5f, 0.0f);
}

#ifdef DENOISER_GUIDES
RWTexture2D<float>  g_outViewZ  : register(u0);
RWTexture2D<float4> g_outNormal : register(u1);

// What the denoiser knows of every pixel. False for sky; else `p` is in view space and `normal` in the world.
bool WriteGuide(int2 pixel, out float3 p, out float3 normal, out float roughness)
{
    p = ViewPosition(pixel);
    const float4 encoded = g_normal.Load(int3(pixel, 0));
    float3 n;
    const bool surface = p.z < SkyZ && DecodeNormal(encoded, n);
    normal = surface ? normalize(mul(n, (float3x3)InvView)) : float3(0.0f, 0.0f, 1.0f);
    roughness = encoded.w;
    g_outViewZ[pixel]  = surface ? p.z : SkyZ;
    g_outNormal[pixel] = surface ? PackNormalRoughness(normal, roughness) : 0.5f;
    return surface;
}

// The pixel thread `id` traces; its signal goes to u2 at `id`. At half rate that is one of a pair, in the
// checkerboard NRD expects (Denoiser::Denoise), and the other one's guides are written here.
bool TracedPixel(int2 id, out int2 pixel)
{
    pixel = id;
    if (HalfRate != 0)
    {
        id.x *= 2;
        pixel = int2(min(id.x + int((uint(id.y) ^ NoiseIndex) & 1u), int(Size.x) - 1), id.y);
        const int2 other = int2(pixel.x ^ 1, pixel.y);
        float3 p, n;
        float  roughness;
        if (all(other < int2(Size)))
            WriteGuide(other, p, n, roughness);
    }
    return all(id < int2(Size));
}
#endif

// The R2 sequence along the Hilbert curve, in 32-bit fixed point so that it never loses precision.
float2 PixelNoise(uint2 pixel, uint index)
{
    index = HilbertIndex(pixel.x & 63u, pixel.y & 63u) + 288u * index;
    return float2(index * uint2(3242174889u, 2447445414u)) * 2.3283064e-10f;
}

#endif
