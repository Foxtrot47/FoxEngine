// Nearest and farthest view depth of every 8x8 pixel block (OcclusionCuller).

cbuffer DepthMinMaxCB : register(b0)
{
    float DepthScale; // view depth = DepthBias / (depth - DepthScale)
    float DepthBias;
    uint2 Size;
};

Texture2D<float>    g_depth  : register(t0);
// Two texels per block: nearest, then farthest. R32F is a storage format every device has.
[[vk::image_format("r32f")]] RWTexture2D<float> g_output : register(u0);

[numthreads(8, 8, 1)]
void CS_Main(uint3 id : SV_DispatchThreadID)
{
    const uint2 first = id.xy * 8;
    if (any(first >= Size))
        return;

    float nearest = 1.0f, farthest = 0.0f;
    [loop] for (uint y = 0; y < 8; ++y)
        [loop] for (uint x = 0; x < 8; ++x)
        {
            const float depth = g_depth.Load(int3(min(first + uint2(x, y), Size - 1), 0));
            nearest  = min(nearest, depth);
            farthest = max(farthest, depth);
        }
    const uint2 texel = uint2(id.x * 2, id.y);
    g_output[texel] = DepthBias / (nearest - DepthScale);
    g_output[texel + uint2(1, 0)] = DepthBias / (farthest - DepthScale);
}
