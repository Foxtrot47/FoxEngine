// Per-frame constants every lit shader reads.
#ifndef FOX_FRAME_HLSLI
#define FOX_FRAME_HLSLI

cbuffer LightCB : register(b1)
{
    float3 LightDir;      float  IBLIntensity;
    float3 LightColor;    float  DiffuseIBLSaturation;
    float3 CameraPos;     float  DebugLightMode;  // 0=normal, 1=force lit, 2=show NdotL
    row_major matrix LightViewProj;
};

// Per-frame forward parameters.
cbuffer ForwardShadowCB : register(b4)
{
    float FrameIndex;         // dither animation step for cutout coverage
    float CutoutDitherWidth;  // 0 disables the dithered cutout threshold
    float PreExposure;        // lit output = radiance * PreExposure (ToneMap pre-exposure)
    float EnvDecode;          // 1 / storage scale of the global IBL maps (t4, t10)
    float SelfLitRefExposure; // emissive exposure weighting starts above this exposure
    float RayReflectionLimit; // roughness from which surfaces keep the probes; 0 = no ray-traced reflections
    float RayReflectionExposure; // what the ray-traced reflections are multiplied by, in place of PreExposure
    float Time;               // s, moves water
};

// Interleaved gradient noise in [0, 1) (Jimenez 2014), for dithering
// that resolves stably under TAA/FSR.
float InterleavedGradientNoise(float2 p)
{
    return frac(52.9829189f * frac(dot(p, float2(0.06711056f, 0.00583715f))));
}

#endif
