// GlobalIllumination.hlsl: updates one cascade of light probes (Renderer/GlobalIllumination.h), after Majercik et al.,
// "Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields", 2019.
// GI_PASS=0: forgets the probes that came in when the grid moved.
// GI_PASS=1: traces every probe's rays: pre-exposed light and distance, negative from behind a surface.
// GI_PASS=2: blends them into the irradiance, GI_PASS=3: into the distances.
// GI_PASS=4: moves probes out of and away from surfaces, and switches off those that stay inside.
#ifndef GI_PASS
#define GI_PASS 1
#endif

#if GI_PASS == 1
#include "HitShading.hlsli"
#include "Sampling.hlsli"
#endif
#include "GlobalIllumination.hlsli"

static const float GI_MAX_LIGHT = 1000.0f; // pre-exposed; rising exposure must not push old light out of half-float range
static const int GI_RAYS = 128;
static const float GI_SKY = 1e4f; // the distance of rays that hit nothing
static const int GI_FIXED_RAYS = 32; // the same directions every time, for GI_PASS 4 only

cbuffer GIUpdateCB : register(b0)
{
    float4 Rotation[3];
    int4   PreviousBase; // w = 0: the cascade starts over
    int    Cascade;
    float  Hysteresis;   // of the old irradiance, once there is some
    float  Rescale;      // old irradiance to this frame's pre-exposure
    uint   Seed;
};

int3 ProbeGrid(int index)
{
    return GIBase[Cascade].xyz + int3(index % GI_PROBES.x, index / (GI_PROBES.x * GI_PROBES.z), (index / GI_PROBES.x) % GI_PROBES.z);
}

float3 Fibonacci(int i, int count)
{
    const float z = 1.0f - (2.0f * i + 1.0f) / count, r = sqrt(saturate(1.0f - z * z)), phi = 2.39996323f * i;
    return float3(r * cos(phi), r * sin(phi), z);
}

float3 RayDirection(int ray)
{
    if (ray < GI_FIXED_RAYS)
        return Fibonacci(ray, GI_FIXED_RAYS);
    const float3 d = Fibonacci(ray - GI_FIXED_RAYS, GI_RAYS - GI_FIXED_RAYS);
    return d.x * Rotation[0].xyz + d.y * Rotation[1].xyz + d.z * Rotation[2].xyz;
}

#if GI_PASS == 0

RWTexture2D<float4> g_out : register(u0);

[numthreads(64, 1, 1)]
void CS_Main(uint3 id : SV_DispatchThreadID)
{
    const int3 grid = ProbeGrid(int(id.x));
    const int3 before = grid - PreviousBase.xyz;
    if (PreviousBase.w == 0 || any(before < 0) || any(before >= GI_PROBES))
        g_out[GIProbeTile(grid, Cascade)] = 0.0f;
}

#elif GI_PASS == 1

RWTexture2D<float4> g_out : register(u0);

[numthreads(32, 2, 1)]
void CS_Main(uint3 id : SV_DispatchThreadID)
{
    const float  spacing = GISpacing[Cascade];
    const int3   grid = ProbeGrid(int(id.y));
    const float4 probe = g_giProbes.Load(int3(GIProbeTile(grid, Cascade), 0));
    if (probe.w < 0.0f && int(id.x) >= GI_FIXED_RAYS)
    {
        g_out[id.xy] = 0.0f;
        return;
    }
    RayDesc ray;
    ray.Origin    = (float3(grid) + probe.xyz) * spacing;
    ray.Direction = RayDirection(int(id.x));
    ray.TMin      = 0.0f;
    ray.TMax      = 0.99f * GI_SKY;
    const RayHit hit = TraceNearest(ray, 0.0f, 0.15f);
    if (hit.Distance < 0.0f)
    {
        float3 sky = GlobalSky(ray.Direction);
        sky = lerp(dot(sky, float3(0.2126f, 0.7152f, 0.0722f)).xxx, sky, saturate(DiffuseIBLSaturation)) * IBLIntensity;
        g_out[id.xy] = float4(min(sky * PreExposure, GI_MAX_LIGHT), GI_SKY);
        return;
    }
    float3 flat;
    const SurfaceInput point = HitSurfaceInput(hit, ray, flat);
    const bool behind = point.FaceSign < 0.0f && Mat.ExtraParams.x <= 0.5f;
    float3 light = 0.0f;
    if (!behind && int(id.x) >= GI_FIXED_RAYS)
        light = ShadeHit(hit, ray, float2(id.xy) + float(Seed % 64u) * 5.588238f);
    light = all(isfinite(light)) ? min(light * PreExposure, GI_MAX_LIGHT) : 0.0f;
    g_out[id.xy] = float4(light, behind ? -max(hit.Distance, 1e-3f) : hit.Distance);
}

#elif GI_PASS == 2 || GI_PASS == 3

Texture2D<float4> g_rays : register(t0);
#if GI_PASS == 2
RWTexture2D<float4> g_out : register(u0);
static const int TEXELS = GI_IRRADIANCE_TEXELS;
#else
RWTexture2D<float2> g_out : register(u0);
static const int TEXELS = GI_DEPTH_TEXELS;
#endif

// x and y: the texel, over the tiles of all probes in a row; z: rows of probes.
[numthreads(8, 8, 1)]
void CS_Main(uint3 id : SV_DispatchThreadID)
{
    const int side = TEXELS + 2;
    const int2 tileInCascade = int2(id.xy) / side;
    if (tileInCascade.x >= GI_PROBES.x * GI_PROBES.z || tileInCascade.y >= GI_PROBES.y)
        return;
    // The probe that lives in this tile now.
    const int3 slot = int3(tileInCascade.x % GI_PROBES.x, tileInCascade.y, tileInCascade.x / GI_PROBES.x);
    const int3 local = (((slot - GIBase[Cascade].xyz) % GI_PROBES) + GI_PROBES) % GI_PROBES;
    const int  index = local.x + (local.z + local.y * GI_PROBES.z) * GI_PROBES.x;
    const int2 tile = int2(tileInCascade.x, tileInCascade.y + Cascade * GI_PROBES.y);
    const float count = g_giProbes.Load(int3(tile, 0)).w;
    if (count < 0.0f)
        return;
    // Border texels repeat the one that is next to them on the sphere, for bilinear filtering.
    int2 texel = int2(id.xy) - tileInCascade * side - 1;
    if (texel.x < 0 || texel.x >= TEXELS)
        texel = int2(clamp(texel.x, 0, TEXELS - 1), TEXELS - 1 - texel.y);
    if (texel.y < 0 || texel.y >= TEXELS)
        texel = int2(TEXELS - 1 - texel.x, clamp(texel.y, 0, TEXELS - 1));
    const float3 direction = OctDecode((float2(texel) + 0.5f) / TEXELS * 2.0f - 1.0f);

    float4 sum = 0.0f;
    float  weights = 0.0f;
    const float reach = 1.5f * GISpacing[Cascade] * 1.7320508f; // farther makes no difference to the probes' neighbours
    for (int ray = GI_FIXED_RAYS; ray < GI_RAYS; ++ray)
    {
        const float cosine = dot(direction, RayDirection(ray));
        if (cosine <= 0.0f)
            continue;
        const float4 traced = g_rays.Load(int3(ray, index, 0));
#if GI_PASS == 2
        if (traced.w < 0.0f)
            continue;
        const float sky = traced.w >= GI_SKY ? dot(traced.rgb, float3(0.2126f, 0.7152f, 0.0722f)) : 0.0f;
        sum += cosine * float4(traced.rgb, sky);
        weights += cosine;
#else
        const float weight = pow(cosine, 50.0f), distance = min(abs(traced.w), reach);
        sum += weight * float4(distance, distance * distance, 0.0f, 0.0f);
        weights += weight;
#endif
    }
    const int2 at = tile * side + int2(id.xy) - tileInCascade * side;
    const float keep = min(Hysteresis, count / (count + 1.0f)); // a plain average at first
    if (weights <= 1e-6f)
    {
        if (count == 0.0f)
            g_out[at] = 0.0f;
        return;
    }
    sum /= weights;
#if GI_PASS == 2
    g_out[at] = count > 0.0f ? lerp(sum, min(g_out[at] * Rescale, GI_MAX_LIGHT), keep) : sum; // the first time it holds anything
#else
    g_out[at] = count > 0.0f ? lerp(sum.xy, g_out[at], keep) : sum.xy;
#endif
}

#else

Texture2D<float4>   g_rays : register(t0);
RWTexture2D<float4> g_out  : register(u0);

[numthreads(64, 1, 1)]
void CS_Main(uint3 id : SV_DispatchThreadID)
{
    const int2  tile = GIProbeTile(ProbeGrid(int(id.x)), Cascade);
    const float spacing = GISpacing[Cascade];
    float4 probe = g_out[tile];
    int   behind = 0;
    float nearestBack = 1e9f, nearestFront = 1e9f;
    float3 toBack = 0.0f, toFront = 0.0f;
    for (int ray = 0; ray < GI_FIXED_RAYS; ++ray)
    {
        const float distance = g_rays.Load(int3(ray, id.x, 0)).w;
        if (distance < 0.0f)
        {
            ++behind;
            if (-distance < nearestBack)
            {
                nearestBack = -distance;
                toBack = RayDirection(ray);
            }
        }
        else if (distance < nearestFront)
        {
            nearestFront = distance;
            toFront = RayDirection(ray);
        }
    }
    if (behind > GI_FIXED_RAYS / 4)
    {
        const float3 moved = probe.xyz + toBack * (nearestBack / spacing + 0.1f);
        if (all(abs(moved) < 0.45f))
            probe = float4(moved, 0.0f);
        else
            probe.w = -1.0f;
    }
    else if (probe.w < 0.0f)
        probe.w = 0.0f; // out again: the next update fills it
    else
    {
        // Settle early, then stay: a moved probe has to learn its light again.
        const float room = 0.15f * spacing;
        if (probe.w < 4.0f && nearestFront < room)
            probe.xyz = clamp(probe.xyz - toFront * ((room - nearestFront) / spacing), -0.45f, 0.45f);
        probe.w = min(probe.w + 1.0f, 1000.0f);
    }
    g_out[tile] = probe;
}

#endif
