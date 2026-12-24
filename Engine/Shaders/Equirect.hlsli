// Equirectangular map lookup shared by the sky, the environment filter and everything lit by it.
// Sample with U wrapping (longitude) and V clamping: wrapping V blends the two poles.
#ifndef FOX_EQUIRECT_HLSLI
#define FOX_EQUIRECT_HLSLI

// dir: any length but zero. atan2(0, 0) is undefined in SPIR-V, hence the nudge at the poles.
float2 DirectionToEquirect(float3 dir)
{
    dir = normalize(dir);
    float r2 = dot(dir.xz, dir.xz);
    float x  = r2 < 1e-12f ? 1e-6f : dir.x;
    // atan2 instead of asin(dir.y), which loses all precision near the poles.
    return float2(atan2(dir.z, x) * 0.15915494309f + 0.5f,
                  0.5f - atan2(dir.y, sqrt(r2)) * 0.31830988618f);
}

float3 EquirectToDirection(float2 uv)
{
    float longitude = (uv.x - 0.5f) * 6.28318530718f;
    float latitude  = (0.5f - uv.y) * 3.14159265359f;
    float cosLat    = cos(latitude);
    return float3(cosLat * cos(longitude), sin(latitude), cosLat * sin(longitude));
}

#endif
