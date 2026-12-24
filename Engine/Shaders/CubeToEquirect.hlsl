// CubeToEquirect.hlsl — resamples a captured reflection probe cube into the
// equirectangular layout used by the IBL maps (same mapping as EnvironmentFilter).
TextureCube  Source        : register(t0);
SamplerState LinearSampler : register(s0);

#include "Fullscreen.hlsli"
#include "Equirect.hlsli"

float4 PS_Main(VSOutput input) : SV_TARGET
{
    float3 dir = EquirectToDirection(input.uv);
    return float4(Source.SampleLevel(LinearSampler, dir, 0).rgb, 1.0);
}
