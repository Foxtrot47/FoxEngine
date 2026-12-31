// Temporal Anti-Aliasing resolve.
// Blends the current HDR frame with reprojected history, using per-pixel
// motion vectors (velocity buffer) and a 3x3 neighborhood clip to reject
// stale history. Sky pixels (depth == 1) reproject via camera matrices.

Texture2D    g_scene    : register(t0);  // current HDR color
Texture2D    g_history  : register(t1);  // accumulated HDR history
Texture2D    g_velocity : register(t2);  // UV-space motion vectors
Texture2D    g_depth    : register(t3);  // scene depth
SamplerState g_point    : register(s0);
SamplerState g_linear   : register(s1);

cbuffer TAACB : register(b0)
{
    row_major matrix InvViewProj;   // current frame, jitter-free
    row_major matrix PrevViewProj;  // last frame, jitter-free
    float2 RcpFrame;    // 1 / render target size
    float  BlendFactor; // history weight (e.g. 0.9)
    float  Reset;       // 1 = discard history this frame
    float  ClampGamma;  // variance clip width in stddevs (higher = calmer, more ghosting)
    float  HistoryScale; // pre-exposure now / when the history was written
    float2 _pad;
};

#include "Fullscreen.hlsli"

float Luma(float3 rgb)
{
    return dot(rgb, float3(0.2126f, 0.7152f, 0.0722f));
}

// Resolve in tonemapped space so HDR fireflies cannot dominate the
// neighborhood statistics (inverted after blending).
float3 TonemapWeight(float3 c)   { return c / (1.0f + Luma(c)); }
float3 TonemapUnweight(float3 c) { return c / max(1.0f - Luma(c), 1e-4f); }

float3 ToYCoCg(float3 c)
{
    return float3(0.25f * c.r + 0.5f * c.g + 0.25f * c.b, 0.5f * (c.r - c.b), -0.25f * c.r + 0.5f * c.g - 0.25f * c.b);
}
float3 FromYCoCg(float3 c)
{
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

// Catmull-Rom in 5 bilinear taps (Jimenez 2016). Bilinear alone would blur the history again every moving frame.
float3 SampleHistory(float2 uv)
{
    float2 position = uv / RcpFrame;
    float2 center = floor(position - 0.5f) + 0.5f;
    float2 f = position - center;
    float2 w0 = f * (-0.5f + f * (1.0f - 0.5f * f));
    float2 w1 = 1.0f + f * f * (-2.5f + 1.5f * f);
    float2 w2 = f * (0.5f + f * (2.0f - 1.5f * f));
    float2 w3 = f * f * (-0.5f + 0.5f * f);
    float2 w12 = w1 + w2;
    float2 uv0 = (center - 1.0f) * RcpFrame, uv12 = (center + w2 / w12) * RcpFrame, uv3 = (center + 2.0f) * RcpFrame;
    float4 sum = float4(g_history.SampleLevel(g_linear, uv12, 0).rgb, 1.0f) * (w12.x * w12.y);
    sum += float4(g_history.SampleLevel(g_linear, float2(uv12.x, uv0.y), 0).rgb, 1.0f) * (w12.x * w0.y);
    sum += float4(g_history.SampleLevel(g_linear, float2(uv0.x, uv12.y), 0).rgb, 1.0f) * (w0.x * w12.y);
    sum += float4(g_history.SampleLevel(g_linear, float2(uv3.x, uv12.y), 0).rgb, 1.0f) * (w3.x * w12.y);
    sum += float4(g_history.SampleLevel(g_linear, float2(uv12.x, uv3.y), 0).rgb, 1.0f) * (w12.x * w3.y);
    return max(sum.rgb / sum.a, 0.0f);
}

// Velocity of the closest (front-most) pixel in a 3x3 window so silhouette
// edges reproject with the foreground object.
float2 DilatedVelocity(float2 uv, out float closestDepth)
{
    float2 bestUV = uv;
    closestDepth  = 1.0f;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    [unroll]
    for (int x = -1; x <= 1; ++x)
    {
        float2 sampleUV = uv + float2(x, y) * RcpFrame;
        float  d = g_depth.SampleLevel(g_point, sampleUV, 0).r;
        if (d < closestDepth)
        {
            closestDepth = d;
            bestUV = sampleUV;
        }
    }
    return g_velocity.SampleLevel(g_point, bestUV, 0).rg;
}

// Camera-only reprojection for pixels the geometry pass never touched (sky).
float2 SkyVelocity(float2 uv)
{
    float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    float4 world = mul(float4(ndc, 1.0f, 1.0f), InvViewProj);
    float4 prev  = mul(world, PrevViewProj);
    float2 prevNDC = prev.xy / prev.w;
    return (ndc - prevNDC) * float2(0.5f, -0.5f);
}

float4 PS_Main(VSOutput input) : SV_TARGET
{
    float2 uv = input.uv;
    float3 curr = g_scene.SampleLevel(g_point, uv, 0).rgb;

    float  closestDepth;
    float2 velocity = DilatedVelocity(uv, closestDepth);
    if (closestDepth >= 0.99999f)
        velocity = SkyVelocity(uv);

    float2 prevUV = uv - velocity;
    bool offscreen = !(all(prevUV >= 0.0f) && all(prevUV <= 1.0f)); // also when it is NaN
    if (Reset > 0.5f || offscreen)
        return float4(curr, 1.0f);

    // Variance clipping in tonemapped YCoCg: a mean/stddev box of the 3x3 neighborhood.
    float3 currT = ToYCoCg(TonemapWeight(curr));
    float3 m1 = currT;
    float3 m2 = currT * currT;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    [unroll]
    for (int x = -1; x <= 1; ++x)
    {
        if (x == 0 && y == 0) continue;
        float3 c = ToYCoCg(TonemapWeight(
            g_scene.SampleLevel(g_point, uv + float2(x, y) * RcpFrame, 0).rgb));
        m1 += c;
        m2 += c * c;
    }
    float3 mean  = m1 / 9.0f;
    float3 sigma = sqrt(max(m2 / 9.0f - mean * mean, 0.0f));

    float3 history = ToYCoCg(TonemapWeight(SampleHistory(prevUV) * HistoryScale));
    // Toward the mean rather than per channel, which would shift the hue.
    float3 offset = history - mean;
    // Tighter in motion, where softness shows and flicker does not.
    float gamma = ClampGamma * lerp(1.0f, 0.6f, saturate(0.5f * length(velocity / RcpFrame)));
    float3 beyond = abs(offset) / max(gamma * sigma, 1e-5f);
    history = mean + offset / max(max(beyond.x, max(beyond.y, beyond.z)), 1.0f);

    float3 result = FromYCoCg(lerp(currT, history, BlendFactor));
    return float4(TonemapUnweight(max(result, 0.0f)), 1.0f);
}
