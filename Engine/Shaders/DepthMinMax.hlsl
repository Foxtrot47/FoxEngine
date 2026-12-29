// Nearest and farthest view depth of every 8x8 pixel block (OcclusionCuller).

cbuffer DepthMinMaxCB : register(b0)
{
    float DepthScale; // view depth = DepthBias / (depth - DepthScale)
    float DepthBias;
    uint2 Size;
};

Texture2D<float>    g_depth  : register(t0);
RWTexture2D<float2> g_output : register(u0);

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
    g_output[id.xy] = DepthBias / (float2(nearest, farthest) - DepthScale);
}
