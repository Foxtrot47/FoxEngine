// PathTrace.hlsl: the reference renderer (PathTracer). Every light, shadow and bounce by rays; slow
// and noisy, but right once enough samples are in. Blended surfaces are missing (RayScene).
// PATH_RESOLVE=0: adds samples to the sum, alpha counting those that hit something.
// PATH_RESOLVE=1: writes the average over the scene; pixels that saw only sky keep what is drawn there.
#include "Fullscreen.hlsli"
#include "RayScene.hlsli"
#include "Environment.hlsli"
#include "Lights.hlsli"

cbuffer PathTraceCB : register(b0)
{
    row_major matrix InvView;
    row_major matrix InvProj;
    float2 Size;
    uint   FirstSample; // samples in the sum so far; resolving: all of them
    uint   Samples;     // to add
    uint   Bounces;     // 0: direct light only
    float  SunCosRadius;
    float2 _pathPad;
};

Texture2D<float4> g_sum : register(t0);

static uint g_random;

float Random()
{
    g_random = g_random * 747796405u + 2891336453u;
    const uint word = ((g_random >> ((g_random >> 28u) + 4u)) ^ g_random) * 277803737u;
    return float((word >> 22u) ^ word) * 2.3283064e-10f;
}

float2 Random2()
{
    const float x = Random();
    return float2(x, Random());
}

uint Hash(uint v)
{
    v = v * 747796405u + 2891336453u;
    const uint word = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
    return (word >> 22u) ^ word;
}

float3x3 Basis(float3 n)
{
    const float3 t = normalize(cross(abs(n.y) < 0.99f ? float3(0, 1, 0) : float3(1, 0, 0), n));
    return float3x3(t, cross(n, t), n);
}

float3 Unproject(float2 ndc, float depth)
{
    const float4 p = mul(float4(ndc, depth, 1.0f), InvProj);
    return p.xyz / p.w;
}

// The global sky, without the discs, which the sun and moon lights stand for.
float3 Sky(float3 direction)
{
    return g_prefilteredEnv.SampleLevel(g_envSampler, DirectionToEquirect(direction), 0).rgb * EnvDecode;
}

// A GGX half vector as seen from `v`, both in the frame of the normal (Dupuy and Benyoub 2023).
float3 SampleHalfVector(float3 v, float a, float2 u)
{
    const float3 w = normalize(float3(v.xy * a, v.z));
    const float  phi = 2.0f * PI * u.x;
    const float  z = (1.0f - u.y) * (1.0f + w.z) - w.z;
    const float  r = sqrt(saturate(1.0f - z * z));
    const float3 h = float3(r * cos(phi), r * sin(phi), z) + w;
    return normalize(float3(h.xy * a, max(h.z, 1e-6f)));
}

float SmithLambda(float cosine, float a)
{
    const float c2 = max(cosine * cosine, 1e-8f);
    return 0.5f * (sqrt(1.0f + a * a * (1.0f - c2) / c2) - 1.0f);
}

// Reflects V about a random microfacet; returns what the reflection carries besides Fresnel.
float SampleSpecular(float3 n, float3 V, float roughness, out float3 L, out float cosine)
{
    const float3x3 frame = Basis(n);
    const float a = roughness * roughness;
    const float3 v = mul(frame, V);
    const float3 h = SampleHalfVector(v, a, Random2());
    const float3 l = reflect(-v, h);
    L = mul(l, frame);
    cosine = saturate(dot(v, h));
    if (l.z <= 0.0f)
        return 0.0f;
    const float lambda = 1.0f + SmithLambda(v.z, a);
    return lambda / (lambda + SmithLambda(l.z, a));
}

RayDesc MakeRay(float3 origin, float3 direction, float distance)
{
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = direction;
    ray.TMin      = 0.0f;
    ray.TMax      = distance;
    return ray;
}

// Where a ray from the surface starts: off the side of it that L is on.
float3 LeaveSurface(float3 position, float3 flat, float3 L, float offset)
{
    return position + flat * (dot(flat, L) >= 0.0f ? offset : -offset);
}

// The sun, point and spot lights, as Basic.hlsl shades them but with rays for shadows.
float3 DirectLight(Surface s, float3 V, float3 flat, float offset, float width)
{
    // Basic.hlsl shades billboards from both sides, everything else only the side seen.
    const bool billboard = Mat.ExtraParams.x > 0.5f, shadowed = Mat.ReceiveShadows > 0.5f;
    float3 color = 0.0f;
    if (dot(LightColor, LightColor) > 0.0f)
    {
        const float2 u = Random2();
        const float  c = lerp(SunCosRadius, 1.0f, u.x), r = sqrt(saturate(1.0f - c * c));
        const float3 axis = normalize(LightDir);
        const float3 L = mul(float3(r * cos(2.0f * PI * u.y), r * sin(2.0f * PI * u.y), c), Basis(axis));
        if (!shadowed || (billboard || dot(flat, L) > 0.0f) && TraceVisible(MakeRay(LeaveSurface(s.WorldPos, flat, L, offset), L, 1e5f), width))
            color += SunLight(s, V, L);
    }
    float3 L;
    float  d, cone, atten;
    for (int i = 0; i < NumPointLights; ++i)
        if (PointLightAt(i, s.WorldPos, L, d, atten) &&
            (!shadowed || all(PointLights[i].ShadowTiles0 < 0) && all(PointLights[i].ShadowTiles1.xy < 0) || // casts no shadows
             (billboard || dot(flat, L) > 0.0f) && TraceVisible(MakeRay(LeaveSurface(s.WorldPos, flat, L, offset), L, d), width)))
            color += atten * PointLights[i].Color * EvaluateBrdf(s, V, L);
    for (int j = 0; j < NumSpotLights; ++j)
        if (SpotLightAt(j, s.WorldPos, L, d, cone, atten) &&
            (!shadowed || SpotLights[j].ShadowTile < 0 || (billboard || dot(flat, L) > 0.0f) && TraceVisible(MakeRay(LeaveSurface(s.WorldPos, flat, L, offset), L, d), width)))
            color += cone * atten * SpotLights[j].Color * EvaluateBrdf(s, V, L);
    return color;
}

float Luminance(float3 c) { return dot(c, float3(0.2126f, 0.7152f, 0.0722f)); }

// Light arriving along the ray; `hitSomething` is false when it went straight to the sky.
float3 TracePath(RayDesc ray, float spread, out bool hitSomething)
{
    float3 radiance = 0.0f, throughput = 1.0f;
    float  width = 0.0f;
    bool   diffused = false; // by the last surface
    hitSomething = false;
    for (uint bounce = 0;; ++bounce)
    {
        const RayHit hit = TraceNearest(ray, width, spread);
        if (hit.Distance < 0.0f)
        {
            float3 sky = Sky(ray.Direction) * (bounce == 0 ? 1.0f : IBLIntensity);
            if (diffused) // the look setting of IBL's diffuse part
                sky = lerp(Luminance(sky).xxx, sky, saturate(DiffuseIBLSaturation));
            return radiance + throughput * sky;
        }
        hitSomething = true;
        width = hit.Width;

        float3 flat;
        const SurfaceInput point = HitSurfaceInput(hit, ray, flat);
        Surface s = EvaluateHit(point);
        const float3 V = -ray.Direction;
        // Normal maps can turn the surface away from the ray that sees it.
        if (dot(s.N, V) < 0.02f)
            s.N = normalize(s.N + V * (0.02f - dot(s.N, V)));
        if (dot(s.Ng, V) < 0.02f)
            s.Ng = normalize(s.Ng + V * (0.02f - dot(s.Ng, V)));

        const float overRef = PreExposure / max(SelfLitRefExposure, 1e-8f);
        const float selfLit = overRef > 1.0f ? pow(overRef, saturate(Mat.ExtraParams.y) - 1.0f) : 1.0f;
        radiance += throughput * SurfaceEmission(point) * (Mat.EmissiveIntensity * selfLit);

        const float offset = 0.001f + 0.0002f * hit.Distance;
        radiance += throughput * DirectLight(s, V, flat, offset, width);
        if (bounce >= Bounces)
            return radiance;

        // One of the lobes, picked by roughly how much each reflects.
        const float coat = s.Coat * F_Schlick(dot(s.Ng, V), 0.04f).x;
        const float specular = Luminance(F_Schlick(dot(s.N, V), s.F0));
        const float diffuse = Luminance(s.Albedo) * (1.0f - s.Metallic) * (1.0f - specular);
        const float pickSpecular = clamp(specular / max(specular + diffuse, 1e-6f), 0.1f, 0.9f);
        float3 L;
        float  cosine;
        diffused = false;
        if (coat > 0.0f && Random() < coat)
        {
            throughput *= SampleSpecular(s.Ng, V, s.CoatRoughness, L, cosine);
            // The pick had the odds of the mean Fresnel term; the microfacet has its own.
            throughput *= s.Coat * F_Schlick(cosine, 0.04f).x / coat;
        }
        else // with odds 1 - coat, which is what the coat lets through (CoatAttenuation)
        {
            if (Random() < pickSpecular)
            {
                throughput *= SampleSpecular(s.N, V, s.Roughness, L, cosine) / pickSpecular;
                throughput *= F_Schlick(cosine, s.F0);
            }
            else
            {
                diffused = true;
                const float2 u = Random2();
                const float  r = sqrt(u.x);
                L = mul(float3(r * cos(2.0f * PI * u.y), r * sin(2.0f * PI * u.y), sqrt(1.0f - u.x)), Basis(s.N));
                const float3 F = F_Schlick(saturate(dot(V, normalize(L + V))), s.F0);
                throughput *= (1.0f - F) * (1.0f - s.Metallic) * s.Albedo / (1.0f - pickSpecular);
            }
        }
        if (Luminance(throughput) <= 0.0f || (dot(L, flat) <= 0.0f && Mat.ExtraParams.x <= 0.5f))
            return radiance;
        if (bounce >= 3)
        {
            const float survive = min(max(throughput.x, max(throughput.y, throughput.z)), 0.95f);
            if (Random() >= survive)
                return radiance;
            throughput /= survive;
        }
        ray = MakeRay(LeaveSurface(s.WorldPos, flat, L, offset), L, 1e5f);
    }
}

float4 PS_Main(VSOutput input) : SV_TARGET
{
#if PATH_RESOLVE
    const float4 sum = g_sum.Load(int3(int2(input.pos.xy), 0));
    if (sum.a <= 0.0f)
        discard;
    return float4(sum.rgb / float(FirstSample) * PreExposure, 1.0f);
#else
    const uint2 pixel = uint2(input.pos.xy);
    float4 sum = 0.0f;
    for (uint i = 0; i < Samples; ++i)
    {
        g_random = Hash(pixel.x + Hash(pixel.y + Hash(FirstSample + i)));
        const float2 at = (float2(pixel) + Random2()) / Size;
        const float2 ndc = float2(at.x * 2.0f - 1.0f, 1.0f - at.y * 2.0f);
        const float3 start = Unproject(ndc, 0.0f), direction = normalize(Unproject(ndc, 1.0f) - start);
        const float3 beside = normalize(Unproject(ndc + float2(0.0f, 2.0f / Size.y), 1.0f) - start);
        bool hit;
        const float3 radiance = TracePath(MakeRay(mul(float4(start, 1.0f), InvView).xyz, mul(direction, (float3x3)InvView), 1e5f),
                                          length(beside - direction), hit);
        if (all(isfinite(radiance)))
            sum += float4(radiance, hit ? 1.0f : 0.0f);
    }
    return sum;
#endif
}
