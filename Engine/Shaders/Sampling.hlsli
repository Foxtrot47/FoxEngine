// Directions for rays, shared by the path tracer and the real-time effects. Include Environment.hlsli first.
#ifndef FOX_SAMPLING_HLSLI
#define FOX_SAMPLING_HLSLI

float3x3 Basis(float3 n)
{
    const float3 t = normalize(cross(abs(n.y) < 0.99f ? float3(0, 1, 0) : float3(1, 0, 0), n));
    return float3x3(t, cross(n, t), n);
}

// The global sky, without the discs, which the sun and moon lights stand for.
float3 GlobalSky(float3 direction)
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

#endif
