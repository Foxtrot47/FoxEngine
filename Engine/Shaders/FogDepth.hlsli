// Scene depth a half-resolution fog texel stands for: the full-resolution texel its centre maps
// into. At even sizes that is a corner between texels, where a point sampler's choice is up to
// rounding, so the march and the upsample both compute the index instead.
#ifndef FOX_FOG_DEPTH_HLSLI
#define FOX_FOG_DEPTH_HLSLI

float FogDepth(Texture2D depth, int2 fogTexel, int2 fogSize)
{
    int2 size;
    depth.GetDimensions(size.x, size.y);
    return depth.Load(int3((2 * fogTexel + 1) * size / (2 * fogSize), 0)).r;
}

#endif
