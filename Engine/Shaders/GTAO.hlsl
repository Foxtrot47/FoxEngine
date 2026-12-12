// GTAO.hlsl — Ground Truth Ambient Occlusion (Jimenez et al., "Practical Realtime
// Strategies for Accurate Indirect Occlusion", 2016), structured after Intel's XeGTAO.
//
// One file, one pixel shader per GTAO_PASS:
//   0  linearise hardware depth into view-space Z (mip 0 of the prefiltered chain)
//   1  downsample the Z chain (weighted so far samples do not smear over near ones)
//   2  horizon search + analytic cosine-weighted arc integral -> visibility
//   3  edge-aware 3x3 denoise of the visibility
//   4  last denoise (optional) + composite into the HDR scene (multiply blend)
//   5  temporal accumulation: reproject last frame's visibility (velocity buffer), reject
//      by depth, clip to the neighbourhood, blend. The search noise rotates per frame, so
//      the history converges on the noise-free value; the spatial filter only cleans up
//      what is still unconverged (fresh disocclusions).
//
// View space is left-handed (+X right, +Y up, +Z forward), depth is standard-Z.

#ifndef GTAO_PASS
#define GTAO_PASS 2
#endif

#define GTAO_PI      3.14159265359f
#define GTAO_HALF_PI 1.57079632679f

cbuffer GTAOCB : register(b0)
{
    float4 NDCToView;       // view.xy = z * (uv * NDCToView.xy + NDCToView.zw)
    float2 ViewportSize;
    float2 PixelSize;
    float  ProjC;           // proj._33: view z = ProjD / (depth - ProjC)
    float  ProjD;           // proj._43
    float  SkyZ;            // view z of depth 1.0 (no geometry)
    float  EffectRadius;    // metres
    float  FalloffRange;    // fraction of the radius over which an occluder fades out
    float  FinalPower;
    float  ThinOccluder;    // 0..1: how much a thin occluder is allowed to be seen through
    float  SampleDistPower;
    float  MipOffset;       // depth chain mip = log2(pixel offset) - MipOffset
    float  MaxScreenRadius; // pixels
    float  BounceAlbedo;    // multi-bounce albedo, 0 = off
    float  DirectLightAO;   // share of the AO kept on pixels lit by the sun
    int    SliceCount;
    int    StepCount;      // per side of a slice
    uint   NoiseIndex;
    int    ApplyFilter;     // pass 4: run the denoise filter
    float  TemporalFrames;  // pass 5: history length cap (frames)
    int    HistoryValid;    // pass 5: 0 = no usable history, take the raw value
    float2 JitterDeltaUV;   // pass 5: (previous - current) projection jitter, in uv
    row_major float4x4 CurrToPrevView; // pass 5: current view space -> previous view space
};

struct VSOutput
{
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOutput VS_Main(float2 pos : POSITION, float2 uv : TEXCOORD0)
{
    VSOutput o;
    o.pos = float4(pos, 0.0f, 1.0f);
    o.uv  = uv;
    return o;
}

SamplerState g_point : register(s0);

float3 ViewPos(float2 uv, float z)
{
    return float3(z * (uv * NDCToView.xy + NDCToView.zw), z);
}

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

// ---------------------------------------------------------------------------------
#if GTAO_PASS == 0

Texture2D<float> g_depth : register(t0);

float PS_Main(VSOutput input) : SV_TARGET
{
    float d = g_depth.Load(int3(int2(input.pos.xy), 0));
    return d >= 1.0f ? SkyZ : ProjD / (d - ProjC);
}

// ---------------------------------------------------------------------------------
#elif GTAO_PASS == 1

Texture2D<float> g_srcMip : register(t0); // single mip of the chain: the previous level

float PS_Main(VSOutput input) : SV_TARGET
{
    uint sw, sh;
    g_srcMip.GetDimensions(sw, sh);
    int2 base = int2(input.pos.xy) * 2;
    int2 hi   = int2(sw, sh) - 1;
    float z0 = g_srcMip.Load(int3(min(base,               hi), 0));
    float z1 = g_srcMip.Load(int3(min(base + int2(1, 0),  hi), 0));
    float z2 = g_srcMip.Load(int3(min(base + int2(0, 1),  hi), 0));
    float z3 = g_srcMip.Load(int3(min(base + int2(1, 1),  hi), 0));

    // Weight each texel by how close it is to the farthest one in the footprint,
    // within the occlusion falloff: a distant background keeps its own depth.
    float maxZ = max(max(z0, z1), max(z2, z3));
    float radius      = 0.75f * EffectRadius;
    float falloff     = max(FalloffRange * radius, 1e-4f);
    float falloffMul  = -1.0f / falloff;
    float falloffAdd  = (radius * (1.0f - FalloffRange)) / falloff + 1.0f;
    float w0 = saturate((maxZ - z0) * falloffMul + falloffAdd);
    float w1 = saturate((maxZ - z1) * falloffMul + falloffAdd);
    float w2 = saturate((maxZ - z2) * falloffMul + falloffAdd);
    float w3 = saturate((maxZ - z3) * falloffMul + falloffAdd);
    float sum = max(w0 + w1 + w2 + w3, 1e-5f);
    return (w0 * z0 + w1 * z1 + w2 * z2 + w3 * z3) / sum;
}

// ---------------------------------------------------------------------------------
#elif GTAO_PASS == 2

Texture2D<float>  g_viewZ  : register(t0); // prefiltered view-space Z, full mip chain
Texture2D<float4> g_normal : register(t1); // view normal * 0.5 + 0.5 (xyz), sun fraction (w)

// Index along a Hilbert curve over a 64x64 tile: neighbouring indices are neighbouring
// pixels, so the R2 sequence below gives a blue-noise-like spatial distribution.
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

float2 SpatioTemporalNoise(uint2 pix, uint frame)
{
    uint index = HilbertIndex(pix.x & 63u, pix.y & 63u);
    index += 288u * (frame % 64u);
    return frac(0.5f + float(index) * float2(0.75487766624669276f, 0.56984029099805327f));
}

float FastACos(float x)
{
    // Lagarde's polynomial, max error ~1e-4 rad.
    float a = abs(x);
    float r = sqrt(saturate(1.0f - a)) * (1.5707288f + a * (-0.2121144f + a * (0.0742610f - a * 0.0187293f)));
    return x >= 0.0f ? r : GTAO_PI - r;
}

float PS_Main(VSOutput input) : SV_TARGET
{
    int2   pix = int2(input.pos.xy);
    float2 uv  = input.pos.xy * PixelSize;

    float z = g_viewZ.Load(int3(pix, 0));
    if (z >= SkyZ * 0.9999f) return 1.0f;

    float3 N;
    if (!DecodeNormal(g_normal.Load(int3(pix, 0)), N)) return 1.0f;

    float3 pos     = ViewPos(uv, z);
    float3 viewVec = normalize(-pos);

    // Screen-space footprint of the world-space radius at this depth.
    float  pixelWorld    = z * NDCToView.x * PixelSize.x;
    float  screenRadius  = min(EffectRadius / pixelWorld, MaxScreenRadius);
    if (screenRadius < 1.5f) return 1.0f;
    // Radii that shrink below a few pixels cannot resolve a horizon: fade the effect out.
    float  radiusFade = saturate((screenRadius - 1.5f) / 6.0f);
    // The horizon search skips the centre texels, which would otherwise read as unoccluded.
    float  minS = 1.3f / screenRadius;

    float  falloff    = max(FalloffRange * EffectRadius, 1e-4f);
    float  falloffMul = -1.0f / falloff;
    float  falloffAdd = (EffectRadius * (1.0f - FalloffRange)) / falloff + 1.0f;

    float2 noise       = SpatioTemporalNoise(uint2(pix), NoiseIndex);
    float  noiseSlice  = noise.x;
    float  noiseSample = noise.y;

    // Keep the undersampling compensation separate so planar horizon normalization
    // does not turn it into an occlusion bias.
    float underSampleBias = saturate((10.0f - screenRadius) / 100.0f) * 0.5f;
    float visibilityDelta = 0.0f;

    [loop]
    for (int slice = 0; slice < SliceCount; ++slice)
    {
        float phi = (float(slice) + noiseSlice) / float(SliceCount) * GTAO_PI;
        float sinPhi, cosPhi;
        sincos(phi, sinPhi, cosPhi);
        // +direction in view space is (cos, sin); in uv space (y down) it is (cos, -sin).
        float2 omega        = float2(cosPhi, -sinPhi);
        float3 directionVec = float3(cosPhi, sinPhi, 0.0f);

        float3 orthoDirectionVec = directionVec - dot(directionVec, viewVec) * viewVec;
        float3 axisVec           = normalize(cross(orthoDirectionVec, viewVec));
        float3 projectedNormal   = N - axisVec * dot(N, axisVec);
        float  projectedLen      = max(length(projectedNormal), 1e-4f);

        float signNorm = sign(dot(orthoDirectionVec, projectedNormal));
        float cosNorm  = saturate(dot(projectedNormal, viewVec) / projectedLen);
        float n        = signNorm * FastACos(cosNorm);

        // The tangent plane's horizons: nothing below them can occlude.
        float lowHorizonCos0 = cos(n + GTAO_HALF_PI);
        float lowHorizonCos1 = cos(n - GTAO_HALF_PI);
        projectedLen = lerp(projectedLen, 1.0f, 0.05f);

        // The analytic integral is not exactly one for every view angle. Subtract its
        // unoccluded tangent-plane value per slice, then add the change caused by samples.
        float baseH0 = n + clamp(-FastACos(clamp(lowHorizonCos1, -1.0f, 1.0f)) - n,
                                 -GTAO_HALF_PI, GTAO_HALF_PI);
        float baseH1 = n + clamp(FastACos(clamp(lowHorizonCos0, -1.0f, 1.0f)) - n,
                                 -GTAO_HALF_PI, GTAO_HALF_PI);
        float baseArc0 = (cosNorm + 2.0f * baseH0 * sin(n) -
                          cos(2.0f * baseH0 - n)) * 0.25f;
        float baseArc1 = (cosNorm + 2.0f * baseH1 * sin(n) -
                          cos(2.0f * baseH1 - n)) * 0.25f;
        float baseVisibility = projectedLen * (baseArc0 + baseArc1);
        float horizonCos0 = lowHorizonCos0;
        float horizonCos1 = lowHorizonCos1;

        [loop]
        for (int stepIdx = 0; stepIdx < StepCount; ++stepIdx)
        {
            float stepNoise = frac(noiseSample + float(slice + stepIdx * StepCount) * 0.6180339887498948f);
            float s = (float(stepIdx) + stepNoise) / float(StepCount);
            s = pow(s, SampleDistPower) + minS;

            float2 offsetPx = s * omega * screenRadius;
            // Whole mip levels, so the texel the depth came from is known exactly.
            float  mip     = floor(clamp(log2(max(length(offsetPx), 1.0f)) - MipOffset, 0.0f, 4.0f) + 0.5f);
            float2 offset  = round(offsetPx) * PixelSize;
            float2 mipSize = max(floor(ViewportSize * exp2(-mip)), 1.0f);

            float2 uv0 = uv + offset;
            float2 uv1 = uv - offset;
            // A coarse texel's depth belongs to its centre, not to wherever inside it the
            // sample landed: reconstructing at uv0 would tilt the surface (false occlusion
            // on slopes).
            float2 uvT0 = (clamp(floor(uv0 * mipSize), 0.0f, mipSize - 1.0f) + 0.5f) / mipSize;
            float2 uvT1 = (clamp(floor(uv1 * mipSize), 0.0f, mipSize - 1.0f) + 0.5f) / mipSize;
            float  z0  = g_viewZ.SampleLevel(g_point, uvT0, mip);
            float  z1  = g_viewZ.SampleLevel(g_point, uvT1, mip);

            float3 delta0 = ViewPos(uvT0, z0) - pos;
            float3 delta1 = ViewPos(uvT1, z1) - pos;
            float  dist0  = max(length(delta0), 1e-5f);
            float  dist1  = max(length(delta1), 1e-5f);

            // Fade distant occluders out, and never occlude from outside the screen.
            float in0 = all(saturate(uv0) == uv0) ? 1.0f : 0.0f;
            float in1 = all(saturate(uv1) == uv1) ? 1.0f : 0.0f;
            float weight0 = saturate(dist0 * falloffMul + falloffAdd) * in0;
            float weight1 = saturate(dist1 * falloffMul + falloffAdd) * in1;

            // Samples on the receiver's tangent plane are not occluders. Suppress the
            // small angular error caused by reconstructing them from a coarser depth mip.
            float planeWeight0 = smoothstep(0.001f, 0.05f, abs(dot(N, delta0 / dist0)));
            float planeWeight1 = smoothstep(0.001f, 0.05f, abs(dot(N, delta1 / dist1)));
            float shc0 = lerp(lowHorizonCos0, dot(delta0 / dist0, viewVec), weight0 * planeWeight0);
            float shc1 = lerp(lowHorizonCos1, dot(delta1 / dist1, viewVec), weight1 * planeWeight1);

            // A sample below the current horizon pulls it down a little (thin occluders).
            horizonCos0 = shc0 > horizonCos0 ? shc0 : lerp(horizonCos0, shc0, ThinOccluder);
            horizonCos1 = shc1 > horizonCos1 ? shc1 : lerp(horizonCos1, shc1, ThinOccluder);
        }

        float h0 = -FastACos(clamp(horizonCos1, -1.0f, 1.0f));
        float h1 =  FastACos(clamp(horizonCos0, -1.0f, 1.0f));
        h0 = n + clamp(h0 - n, -GTAO_HALF_PI, GTAO_HALF_PI);
        h1 = n + clamp(h1 - n, -GTAO_HALF_PI, GTAO_HALF_PI);

        // Analytic integral of the cosine-weighted visible arc.
        float sinN = sin(n);
        float iarc0 = (cosNorm + 2.0f * h0 * sinN - cos(2.0f * h0 - n)) * 0.25f;
        float iarc1 = (cosNorm + 2.0f * h1 * sinN - cos(2.0f * h1 - n)) * 0.25f;
        visibilityDelta += projectedLen * (iarc0 + iarc1) - baseVisibility;
    }

    // Linear and not clamped to 1: a noisy estimate of an unoccluded surface straddles 1,
    // and clamping each frame would pull the accumulated mean below it. The contrast
    // power and the clamp are applied once, after accumulation (pass 4).
    float visibility = max(1.0f + underSampleBias +
                           visibilityDelta / float(SliceCount), 0.0f);
    return lerp(1.0f, visibility, radiusFade);
}

// ---------------------------------------------------------------------------------
#elif GTAO_PASS == 5

// Catmull-Rom weights of the taps at -1, 0, 1, 2 for a fractional position t.
float4 CatmullRom(float t)
{
    float t2 = t * t, t3 = t2 * t;
    return float4(-0.5f * t3 + t2 - 0.5f * t,
                   1.5f * t3 - 2.5f * t2 + 1.0f,
                  -1.5f * t3 + 2.0f * t2 + 0.5f * t,
                   0.5f * t3 - 0.5f * t2);
}

Texture2D<float>  g_ao       : register(t0); // raw visibility, this frame
Texture2D<float4> g_history  : register(t1); // (visibility, view z, sample count) last frame
Texture2D<float>  g_viewZ    : register(t2);
Texture2D<float2> g_velocity : register(t3); // uv-space motion, current - previous

float4 PS_Main(VSOutput input) : SV_TARGET
{
    int2 pix  = int2(input.pos.xy);
    int2 maxP = int2(ViewportSize) - 1;
    float z   = g_viewZ.Load(int3(pix, 0));
    float ao  = g_ao.Load(int3(pix, 0));
    if (z >= SkyZ * 0.9999f) return float4(1.0f, z, 0.0f, 0.0f);

    // Depth tolerance: relative, plus the surface's own slope (the smaller of each axis'
    // two one-sided differences, so a silhouette does not widen it).
    float zL = g_viewZ.Load(int3(clamp(pix + int2(-1, 0), 0, maxP), 0));
    float zR = g_viewZ.Load(int3(clamp(pix + int2( 1, 0), 0, maxP), 0));
    float zU = g_viewZ.Load(int3(clamp(pix + int2(0, -1), 0, maxP), 0));
    float zD = g_viewZ.Load(int3(clamp(pix + int2(0,  1), 0, maxP), 0));
    float slope = max(min(abs(zL - z), abs(zR - z)), min(abs(zU - z), abs(zD - z)));
    float tol   = 0.02f * z + 2.0f * slope + 1e-3f;

    if (HistoryValid == 0) return float4(ao, z, 1.0f, 0.0f);

    // The history's depth is in last frame's camera space: compare against where this
    // surface was there, not against its depth now.
    float3 pos   = ViewPos((float2(pix) + 0.5f) * PixelSize, z);
    float  zPrev = mul(float4(pos, 1.0f), CurrToPrevView).z;
    if (zPrev <= 0.0f) return float4(ao, z, 1.0f, 0.0f);

    // Motion vectors are jitter-free; both frames' grids are jittered, so move from this
    // grid to the previous one by the difference of the two jitters.
    float2 vel = g_velocity.Load(int3(pix, 0));
    float2 pp  = float2(pix) + 0.5f - (vel - JitterDeltaUV) * ViewportSize - 0.5f; // history texel coords
    if (any(pp < -0.5f) || any(pp > ViewportSize - 0.5f))
        return float4(ao, z, 1.0f, 0.0f);

    // History fetch. The jitter shifts the lookup by a fraction of a pixel every frame, and
    // a bilinear fetch repeated over a long history blurs it by more than a pixel, so the
    // visibility is read with a Catmull-Rom filter. Every tap is kept only when it saw the
    // same surface; where any of the 16 did not, fall back to the bilinear 2x2.
    int2   b  = int2(floor(pp));
    float2 f  = pp - float2(b);
    float4 wx = CatmullRom(f.x);
    float4 wy = CatmullRom(f.y);
    float cubic = 0.0f, hAO = 0.0f, hCount = 0.0f, hW = 0.0f;
    bool  allValid = true;
    [unroll]
    for (int j = 0; j < 4; ++j)
    {
        [unroll]
        for (int i = 0; i < 4; ++i)
        {
            int2 p = b + int2(i - 1, j - 1);
            if (any(p < 0) || any(p > maxP)) { allValid = false; continue; }
            float4 h     = g_history.Load(int3(p, 0));
            bool   valid = abs(h.y - zPrev) < tol;
            allValid     = allValid && valid;
            cubic       += h.x * wx[i] * wy[j];
            if (i == 1 || i == 2)
            {
                if (j == 1 || j == 2)
                {
                    float w = (i == 2 ? f.x : 1.0f - f.x) * (j == 2 ? f.y : 1.0f - f.y);
                    w *= valid ? 1.0f : 0.0f;
                    hAO    += h.x * w;
                    hCount += h.z * w;
                    hW     += w;
                }
            }
        }
    }
    if (hW < 0.05f) return float4(ao, z, 1.0f, 0.0f); // disoccluded
    hAO    = allValid ? max(cubic, 0.0f) : hAO / hW;
    hCount *= saturate(hW) / hW;

    // Neighbourhood clip (mean +- k sigma of this frame's noisy samples): history from a
    // lighting or geometry change that the depth test missed cannot linger.
    float m1 = 0.0f, m2 = 0.0f, wn = 0.0f;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            int2  p  = clamp(pix + int2(dx, dy), 0, maxP);
            float zs = g_viewZ.Load(int3(p, 0));
            float w  = (dx == 0 && dy == 0) || abs(zs - z) < tol ? 1.0f : 0.0f;
            float a  = g_ao.Load(int3(p, 0));
            m1 += a * w;
            m2 += a * a * w;
            wn += w;
        }
    }
    float mean  = m1 / wn;
    float sigma = sqrt(max(m2 / wn - mean * mean, 0.0f));
    hAO = clamp(hAO, mean - 2.0f * sigma, mean + 2.0f * sigma);

    float count = min(hCount + 1.0f, TemporalFrames);
    return float4(lerp(hAO, ao, 1.0f / count), z, count, 0.0f);
}

// ---------------------------------------------------------------------------------
#else // GTAO_PASS == 3 (denoise) or 4 (denoise + composite)

Texture2D<float>  g_ao     : register(t0);
Texture2D<float>  g_viewZ  : register(t1);
Texture2D<float4> g_normal : register(t2);

// 3x3 binomial filter whose taps are rejected when they leave the centre pixel's
// tangent plane (silhouettes, creases), so occlusion never bleeds across objects.
float FilterAO(int2 pix, float z, float3 N)
{
    int2 hi = int2(ViewportSize) - 1;
    float2 uvC = (float2(pix) + 0.5f) * PixelSize;
    float3 pc  = ViewPos(uvC, z);
    float  tolerance = max(0.02f * z, 1e-3f);

    float ao   = g_ao.Load(int3(pix, 0));
    float sum  = ao * 4.0f;
    float wsum = 4.0f;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            if (dx == 0 && dy == 0) continue;
            int2  p  = clamp(pix + int2(dx, dy), 0, hi);
            float zs = g_viewZ.Load(int3(p, 0));
            float3 ps = ViewPos((float2(p) + 0.5f) * PixelSize, zs);
            float planeDist = abs(dot(N, ps - pc));
            float w = (dx == 0 || dy == 0 ? 2.0f : 1.0f) * saturate(1.0f - planeDist / tolerance);
            sum  += g_ao.Load(int3(p, 0)) * w;
            wsum += w;
        }
    }
    return sum / wsum;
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

float4 PS_Main(VSOutput input) : SV_TARGET
{
    int2  pix = int2(input.pos.xy);
    float z   = g_viewZ.Load(int3(pix, 0));
    float4 enc = g_normal.Load(int3(pix, 0));
    float3 N;
    bool   valid = DecodeNormal(enc, N) && z < SkyZ * 0.9999f;

#if GTAO_PASS == 3
    if (!valid) return float4(1.0f, 1.0f, 1.0f, 1.0f);
    float ao = FilterAO(pix, z, N);
    return float4(ao, ao, ao, 1.0f);
#else
    if (!valid) return float4(1.0f, 1.0f, 1.0f, 1.0f);
    float ao = ApplyFilter != 0 ? FilterAO(pix, z, N) : g_ao.Load(int3(pix, 0));
    ao = max(0.03f, pow(saturate(ao), FinalPower));
    if (BounceAlbedo > 0.0f)
        ao = MultiBounce(ao, BounceAlbedo);

    // The image is multiplied as a whole, but AO belongs to ambient light only. Where the
    // sun supplies most of the light, keep just DirectLightAO of the occlusion.
    float sunFrac = saturate(enc.w);
    float keep    = 1.0f - sunFrac * (1.0f - DirectLightAO);
    float f       = 1.0f - (1.0f - ao) * keep;
    return float4(f, f, f, 1.0f);
#endif
}

#endif
