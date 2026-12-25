// Shared by GTAO.hlsl and RTAO.hlsl.
#ifndef FOX_AMBIENT_OCCLUSION_HLSLI
#define FOX_AMBIENT_OCCLUSION_HLSLI

// The normal RT stores view normals as n * 0.5 + 0.5. Mirror, unlit and wireframe pixels
// write a raw (0,0,0) sentinel, which would decode to a plausible (-1,-1,-1); cleared and
// sky pixels decode to zero. Both are invalid. A valid encoding never has a raw length²
// below 0.13.
bool DecodeNormal(float4 enc, out float3 N)
{
    float3 n    = enc.xyz * 2.0f - 1.0f;
    float  len2 = dot(n, n);
    N = n * rsqrt(max(len2, 1e-6f));
    return dot(enc.xyz, enc.xyz) >= 0.01f && len2 >= 0.01f;
}

// Index along a Hilbert curve over a 64x64 tile: neighbouring indices are neighbouring
// pixels, so an R2 sequence over it gives a blue-noise-like spatial distribution.
uint HilbertIndex(uint x, uint y)
{
    uint index = 0;
    [unroll]
    for (uint i = 0; i < 6; ++i)
    {
        uint level = 32u >> i;
        uint rx = (x & level) > 0 ? 1u : 0u;
        uint ry = (y & level) > 0 ? 1u : 0u;
        index += level * level * ((3u * rx) ^ ry);
        if (ry == 0)
        {
            if (rx == 1)
            {
                x = 63u - x;
                y = 63u - y;
            }
            uint t = x; x = y; y = t;
        }
    }
    return index;
}

// Multi-bounce approximation (Jimenez 2016, eq. 10): light scattered between the
// occluders brightens AO on bright surfaces.
float MultiBounce(float visibility, float albedo)
{
    float a =  2.0404f * albedo - 0.3324f;
    float b = -4.7951f * albedo + 0.6417f;
    float c =  2.7552f * albedo + 0.6903f;
    return max(visibility, ((visibility * a + b) * visibility + c) * visibility);
}

#endif
