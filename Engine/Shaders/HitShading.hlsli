// Light that leaves the surface a ray hit, for the real-time effects.
#ifndef FOX_HIT_SHADING_HLSLI
#define FOX_HIT_SHADING_HLSLI

#include "RayScene.hlsli"
#include "Environment.hlsli"
#include "Lights.hlsli"

// Toward the ray's origin, including the ambient light there. `pixel` seeds the shadow filter.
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

#endif
