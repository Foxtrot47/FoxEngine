// GPU histogram auto-exposure (eye adaptation) in absolute EV100.
// Scene radiance becomes luminance through NitsPerUnit (ToneMap::k_nitsPerUnit, the
// engine's sun intensity 2.6 = 100,000 lux convention); EV100 = log2(L cd/m2) + 3
// (reflected-light meter constant K = 12.5). Every level meters on the same scale:
// full sun ~15, a night street ~7-8, full moonlight ~-3 (ProceduralSky::k_moonIrradiance
// is physical), so the same curve works for daylight, a lamp-lit street and a moonlit field.
// The input is pre-exposed (ToneMap::BeginFrame); InvPreExposure divides it back out.
// Samples are depth-weighted (k_meterEdgeWeight within k_meterNearDist metres of the
// camera, full weight beyond k_meterFarDist) before binning: an interior camera's near
// field is cockpit trim (dashboard, wheel, A-pillars), dark by design and not
// something to expose for; its far field (through the windshield) is what an exterior
// camera sees.
// CS_Histogram builds a 256-bin EV100 histogram of the HDR scene before bloom.
// CS_Adapt averages the bins between the k_lowPercent and k_highPercent of the
// weighted histogram (the darkest half and the brightest 5% dropped, as Unreal's
// Low/High Percent and Narkowicz 2016 suggest: expose for the dominant lit part of
// the frame, not for black borders, unlit sky or highlights), clamps it to
// [MinEV100, MaxEV100], adapts it smoothly in EV and exposes it to mid grey 0.18 plus
// a compensation curve over EV100 (UE's Exposure Compensation Curve, HDRP's Curve
// Mapping): night and dusk read darker than day by a bounded amount decided by how
// bright the scene actually is, so a moonlit field still reads dark while a lamp-lit
// street adapts the way the eye does.

cbuffer AutoExposureCB : register(b0)
{
    uint  Width;
    uint  Height;
    float MinHistEV;     // EV100 of histogram bin 1 (bin 0 holds darker pixels)
    float InvHistRange;

    float HistRange;
    float MinEV100;      // adaptation limits
    float MaxEV100;
    float BiasEV;        // log2 of the user exposure bias

    float AdaptSpeedUp;   // dark -> bright
    float AdaptSpeedDown; // bright -> dark
    float DeltaTime;
    uint  ResetHistory;

    float NitsPerUnit;
    float DepthNearZ;
    float DepthFarZ;
    uint  CurveCount;   // 1..8 compensation curve points

    uint  DepthWidth;   // 0 when no depth buffer is available
    uint  DepthHeight;
    float InvPreExposure; // the HDR input is pre-exposed (ToneMap::BeginFrame)
    float _pad;

    float4 Curve[4];    // (EV100, compensation EV) points, ascending: Curve[i / 2].xy / .zw
};

// Weighted-histogram band that is averaged.
static const float k_lowPercent  = 0.50f;
static const float k_highPercent = 0.95f;

// Depth-weighted mean: full weight beyond k_meterFarDist metres, fading to
// k_meterEdgeWeight within k_meterNearDist. Quantized to integer histogram
// weights so InterlockedAdd stays exact.
static const float k_meterNearDist    = 1.2f;
static const float k_meterFarDist     = 4.0f;
static const float k_meterEdgeWeight  = 0.08f;
static const float k_meterWeightScale = 16.0f;

// ---- Pass 1: Build EV100 histogram ----
Texture2D<float4> g_hdrInput : register(t0);
Texture2D<float>  g_depth    : register(t1);
RWByteAddressBuffer g_histOut : register(u0);

groupshared uint s_hist[256];

uint ColorToBin(float3 rgb)
{
    float nits = dot(max(rgb, 0.0f), float3(0.2126f, 0.7152f, 0.0722f)) * (InvPreExposure * NitsPerUnit);
    float ev = log2(max(nits, 1e-20f)) + 3.0f;
    if (ev < MinHistEV)
        return 0;
    return (uint)(saturate((ev - MinHistEV) * InvHistRange) * 254.0f + 1.0f);
}

float LinearDepth(float rawDepth)
{
    return (DepthNearZ * DepthFarZ) / max(DepthFarZ - rawDepth * (DepthFarZ - DepthNearZ), 1e-6f);
}

uint MeterWeight(uint2 pixel)
{
    if (DepthWidth == 0)
        return (uint)k_meterWeightScale;

    // Depth buffer may be a different (render) resolution than the metered
    // image, e.g. under FSR upscaling; remap by normalized position.
    uint2 depthPixel = min(uint2((float2(pixel) + 0.5f) * float2(DepthWidth, DepthHeight) /
                                 float2(Width, Height)),
                           uint2(DepthWidth - 1, DepthHeight - 1));
    float rawDepth = g_depth.Load(int3(depthPixel, 0)).r;
    float dist     = LinearDepth(rawDepth);
    float w = lerp(k_meterEdgeWeight, 1.0f, smoothstep(k_meterNearDist, k_meterFarDist, dist));
    return (uint)max(1.0f, round(w * k_meterWeightScale));
}

[numthreads(16, 16, 1)]
void CS_Histogram(uint3 dispatchID : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    s_hist[groupIndex] = 0;
    GroupMemoryBarrierWithGroupSync();

    if (dispatchID.x < Width && dispatchID.y < Height)
    {
        float3 rgb = g_hdrInput.Load(int3(dispatchID.xy, 0)).rgb;
        if (all(isfinite(rgb)))
            InterlockedAdd(s_hist[ColorToBin(rgb)], MeterWeight(dispatchID.xy));
    }

    GroupMemoryBarrierWithGroupSync();
    uint count = s_hist[groupIndex];
    if (count > 0)
        g_histOut.InterlockedAdd(groupIndex * 4, count);
}

// ---- Pass 2: Percentile-band mean, eye adaptation, compensation ----
ByteAddressBuffer          g_histIn      : register(t0);
// x = exposure, y = adapted EV100, z = metered EV100 (this frame), w = compensation EV
RWStructuredBuffer<float4> g_exposureOut : register(u0);

groupshared uint s_counts[256];

float2 CurvePoint(uint i)
{
    float4 p = Curve[i >> 1];
    return (i & 1) ? p.zw : p.xy;
}

// Piecewise-linear compensation curve, constant beyond its end points.
float Compensation(float ev)
{
    float2 prev = CurvePoint(0);
    if (ev <= prev.x)
        return prev.y;
    [loop] for (uint i = 1; i < CurveCount; ++i)
    {
        float2 next = CurvePoint(i);
        if (ev <= next.x)
            return lerp(prev.y, next.y, (ev - prev.x) / max(next.x - prev.x, 1e-4f));
        prev = next;
    }
    return prev.y;
}

[numthreads(256, 1, 1)]
void CS_Adapt(uint groupIndex : SV_GroupIndex)
{
    s_counts[groupIndex] = g_histIn.Load(groupIndex * 4);
    GroupMemoryBarrierWithGroupSync();

    if (groupIndex != 0)
        return;

    uint total = 0;
    [loop] for (uint i = 0; i < 256; ++i)
        total += s_counts[i];

    float lowCount  = (float)total * k_lowPercent;
    float highCount = (float)total * k_highPercent;
    float accum     = 0.0f;
    float evSum     = 0.0f;
    float weightSum = 0.0f;
    [loop] for (uint b = 0; b < 256; ++b)
    {
        float binStart = accum;
        accum += (float)s_counts[b];
        float used = max(0.0f, min(accum, highCount) - max(binStart, lowCount));
        if (used > 0.0f)
        {
            float binEV = (b == 0) ? MinHistEV : MinHistEV + ((float)(b - 1) / 254.0f) * HistRange;
            evSum     += binEV * used;
            weightSum += used;
        }
    }

    float meteredEV = (weightSum > 0.0f) ? evSum / weightSum : MinHistEV;
    float targetEV  = clamp(meteredEV, MinEV100, MaxEV100);

    float4 prev = g_exposureOut[0];
    float adaptedEV = targetEV;
    if (ResetHistory == 0 && DeltaTime > 0.0f && isfinite(prev.y))
    {
        // A brighter scene (higher EV) adapts at AdaptSpeedUp, a darker one at AdaptSpeedDown.
        float speed = (targetEV > prev.y) ? AdaptSpeedUp : AdaptSpeedDown;
        float alpha = 1.0f - exp(-DeltaTime * speed);
        adaptedEV = lerp(prev.y, targetEV, alpha);
    }

    // Maps the adapted luminance (2^(EV - 3) cd/m2) to mid grey 0.18, shifted by the
    // compensation curve and the user bias.
    float compEV   = Compensation(adaptedEV);
    float exposure = 0.18f * NitsPerUnit * exp2(compEV + BiasEV + 3.0f - adaptedEV);
    g_exposureOut[0] = float4(exposure, adaptedEV, meteredEV, compEV);
}
