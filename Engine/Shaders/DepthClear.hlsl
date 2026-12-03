// Fullscreen triangle depth-only clear for a single viewport tile inside a shadow atlas.
// Bound with PS = nullptr and DepthFunc = ALWAYS so cached neighbor tiles stay untouched.
// Writes z = 0.0 (Reversed-Z far depth).

float4 VS_Main(uint id : SV_VertexID) : SV_POSITION
{
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
}

void PS_Main() {}
