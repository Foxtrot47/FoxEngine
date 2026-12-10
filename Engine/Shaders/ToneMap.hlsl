// Tone mapping pass — reads HDR linear scene, outputs LDR to back buffer.
// Operator 0 = Reinhard, 1 = ACES (Narkowicz 2015 approximation).
// Supports optional GPU auto-exposure (t1) and mesopic/scotopic Purkinje shift in
// low-light regions. The LDR result is always sRGB-encoded for the UNORM swap chain.

Texture2D                g_scene    : register(t0);
StructuredBuffer<float4> g_exposure : register(t1); // x = exposure, y = adapted EV100 (AutoExposure.hlsl)
SamplerState             g_sampler  : register(s0);

cbuffer ToneMapCB : register(b0)
{
    float  Exposure;
    int    Operator;   // 0 = Reinhard, 1 = ACES
    int    AutoExposureEnabled;
    float  Saturation;
    float3 WhiteBalance; // luminance-preserving RGB gains
    float  Contrast;
    float  VignetteIntensity;
    float  VignetteFeather;
    float  PurkinjeStrength;
    float  NitsPerUnit;  // scene radiance unit -> cd/m2 (ToneMap::k_nitsPerUnit)
    float  InvPreExposure; // the HDR input is pre-exposed: true radiance = hdr * InvPreExposure
    uint   FrameIndex;     // animates the output dither
    float  DitherLsb;      // one code of the display format (Renderer::k_displayFormat)
    float  _pad;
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

float3 TonemapReinhard(float3 x)
{
    return x / (1.0f + x);
}

float3 TonemapACES(float3 x)
{
    // Narkowicz 2015 — cheap analytic approximation of the ACES filmic curve.
    const float a = 2.51f, b = 0.03f, c = 2.43f, d = 0.59f, e = 0.14f;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float3 LinearToSRGB(float3 x)
{
    // Piecewise sRGB encode (IEC 61966-2-1).
    float3 lo = x * 12.92f;
    float3 hi = 1.055f * pow(max(x, 0.0001f), 1.0f / 2.4f) - 0.055f;
    return x < 0.0031308f ? lo : hi;
}

// Jimenez 2014 interleaved gradient noise: low-discrepancy across neighbours.
float InterleavedGradientNoise(float2 pixel)
{
    return frac(52.9829189f * frac(dot(pixel, float2(0.06711056f, 0.00583715f))));
}

// PCG hash (Jarzynski & Olano 2020): white noise independent of the IGN term.
uint PcgHash(uint v)
{
    uint state = v * 747796405u + 2891336453u;
    uint word  = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float4 PS_Main(VSOutput input) : SV_TARGET
{
    float3 hdr = max(g_scene.Sample(g_sampler, input.uv).rgb, 0.0f);

    // Mesopic/scotopic Purkinje shift, in EV100 (log2 cd/m2 + 3). Both conditions span
    // the CIE 191:2010 mesopic range, 0.005-5 cd/m2 (EV100 -4.6 to 5.3): the eye is
    // dark-adapted (auto-exposure's adapted EV100, or inferred from manual Exposure)
    // and the pixel itself is dim enough for rods to dominate. Floodlit or headlit
    // tarmac (EV 4-5, a few cd/m2) is cone vision and keeps its colour; moonlit
    // scenery (EV about -4) gets the full shift.
    if (PurkinjeStrength > 0.001f)
    {
        const float k_mesopicLowEV  = -4.6f; // 0.005 cd/m2: fully scotopic below
        const float k_mesopicHighEV = 5.3f;  // 5 cd/m2: fully photopic above
        float adaptedEV = (AutoExposureEnabled != 0)
            ? g_exposure[0].y
            : log2(0.18f * NitsPerUnit / max(Exposure, 1e-9f)) + 3.0f;
        float eyeScotopic = 1.0f - smoothstep(k_mesopicLowEV, k_mesopicHighEV, adaptedEV);
        if (eyeScotopic > 0.001f)
        {
            float rawLum = dot(hdr, float3(0.2126f, 0.7152f, 0.0722f));
            float rodLum = dot(hdr, float3(0.05f, 0.55f, 0.40f));
            float pixelEV = log2(max(rawLum * InvPreExposure * NitsPerUnit, 1e-12f)) + 3.0f;
            float pixelScotopic = 1.0f - smoothstep(k_mesopicLowEV, k_mesopicHighEV, pixelEV);
            float scotopic = eyeScotopic * pixelScotopic * saturate(PurkinjeStrength);
            float3 purkinjeColor = rodLum * float3(0.72f, 0.88f, 1.25f);
            hdr = lerp(hdr, purkinjeColor, scotopic);
        }
    }

    float exposure = (AutoExposureEnabled != 0) ? g_exposure[0].x : Exposure;
    hdr *= max(exposure, 0.0001f) * InvPreExposure;
    hdr *= WhiteBalance; // grade white balance in linear HDR

    float3 ldr;
    if (Operator == 0)
        ldr = TonemapReinhard(hdr);
    else
        ldr = TonemapACES(hdr);

    // Grade in LDR: saturation, then contrast around mid gray.
    float luma = dot(ldr, float3(0.2126f, 0.7152f, 0.0722f));
    ldr = lerp(luma.xxx, ldr, Saturation);
    // Power curve around linear mid grey: a linear pivot at 0.5 clips everything
    // below 0.5 - 0.5 / Contrast to black.
    ldr = saturate(0.18f * pow(max(ldr, 0.0f) / 0.18f, Contrast));

    // Vignette: 0 at center, 1 at corners.
    float dist = length(input.uv - 0.5f) * 1.4142f;
    ldr *= 1.0f - VignetteIntensity *
           smoothstep(1.0f - max(VignetteFeather, 0.001f), 1.0f, dist);

    ldr = LinearToSRGB(ldr);

    // Triangular-PDF dither of +-1 display code in sRGB space, so smooth dark
    // gradients (a moonlit sky sits in the bottom few percent of the range) do not
    // band. TPDF needs two independent uniforms: IGN for even spatial spread plus a
    // PCG hash. IGN steps by the golden-ratio offset 5.588238 px per frame (Jimenez
    // 2014) and the hash is reseeded, so the pattern averages out over time instead
    // of reading as a fixed screen texture. The same noise drives all three channels
    // (luminance grain, no chroma speckle).
    uint2  pixel = uint2(input.pos.xy);
    float  n0 = InterleavedGradientNoise(input.pos.xy + 5.588238f * (float)(FrameIndex & 63u));
    float  n1 = (float)PcgHash(pixel.x ^ PcgHash(pixel.y ^ PcgHash(FrameIndex))) * (1.0f / 4294967296.0f);
    ldr = saturate(ldr + (n0 + n1 - 1.0f) * DitherLsb);

    return float4(ldr, 1.0f);
}
