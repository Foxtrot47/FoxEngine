// Gauge text and bars of a vehicle's dash readout (VehicleDash): textured quads
// in readout space (0..1, y down). The readout holds sRGB values: the images as
// authored, times the gauges' linear colours.
// The readout is shown through its alpha over a dark screen, so the coverage is
// stored steeper than the premultiplied colour: thin text keeps its brightness
// in the mips instead of being dimmed by its coverage twice.
Texture2D    g_image   : register(t0);
SamplerState g_sampler : register(s0);

struct VSIn
{
    float2 position : POSITION;
    float2 uv       : TEXCOORD0;
    float4 color    : COLOR0;
};

struct VSOut
{
    float4 clipPos : SV_POSITION;
    float2 uv      : TEXCOORD0;
    float4 color   : COLOR0;
};

VSOut VS_Main(VSIn input)
{
    VSOut o;
    o.clipPos = float4(input.position.x * 2.0f - 1.0f, 1.0f - input.position.y * 2.0f, 0.0f, 1.0f);
    o.uv      = input.uv;
    o.color   = float4(pow(input.color.rgb, 1.0f / 2.2f), input.color.a);
    return o;
}

float4 PS_Main(VSOut input) : SV_TARGET
{
    const float4 texel = g_image.Sample(g_sampler, input.uv) * input.color;
    return float4(texel.rgb * texel.a, saturate(texel.a * 4.0f));
}
