// CubeToEquirect.hlsl — resamples a captured reflection probe cube into the
// equirectangular layout used by the IBL maps (same mapping as EnvironmentFilter).
TextureCube  Source        : register(t0);
SamplerState LinearSampler : register(s1); // s0 is the fullscreen quad's point sampler

#include "Fullscreen.hlsli"

static const float PI = 3.14159265359;

float4 PS_Main(VSOutput input) : SV_TARGET
{
    float longitude = (input.uv.x - 0.5) * 2.0 * PI;
    float latitude = (0.5 - input.uv.y) * PI;
    float cosLat = cos(latitude);
    float3 dir = float3(cosLat * cos(longitude), sin(latitude), cosLat * sin(longitude));
    return float4(Source.SampleLevel(LinearSampler, dir, 0).rgb, 1.0);
}
