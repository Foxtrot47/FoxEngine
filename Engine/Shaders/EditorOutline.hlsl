// Selection outline (Unreal style) from the EditorOutlineMask target: an
// anti-aliased ~2 px line around each selected object's silhouette (also
// between two touching selected objects), dimmed where the object is
// hidden behind scene geometry, plus a faint fill tint. The primary
// selection is drawn slightly brighter.

#include "EditorView.hlsli"

Texture2D<float4> g_mask : register(t1);

struct VSOutput
{
    float4 pos : SV_POSITION;
};

VSOutput VS_Main(uint vertexId : SV_VertexID)
{
    const float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    VSOutput o;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float4 PS_Main(VSOutput input) : SV_TARGET
{
    const int2 pixel = int2(input.pos.xy);
    const int2 maxPixel = int2(ViewportSize) - 1;
    const float4 center = g_mask.Load(int3(pixel, 0));
    const bool covered = center.r > 0.5;

    float nearestEdge = 8.0;
    float visible = covered ? center.g : 0.0;
    float primary = covered ? center.a : 0.0;
    [unroll] for (int y = -2; y <= 2; ++y)
    {
        [unroll] for (int x = -2; x <= 2; ++x)
        {
            const float4 n = g_mask.Load(int3(clamp(pixel + int2(x, y), int2(0, 0), maxPixel), 0));
            const bool nCovered = n.r > 0.5;
            const bool differs = nCovered != covered ||
                                 (nCovered && abs(n.b - center.b) > 0.5 / 255.0);
            if (differs)
            {
                nearestEdge = min(nearestEdge, length(float2(x, y)));
                if (nCovered)
                {
                    visible = max(visible, n.g);
                    primary = max(primary, n.a);
                }
            }
        }
    }

    // Outside pixels carry most of the width so the line hugs the silhouette.
    const float edge = covered ? saturate(1.5 - nearestEdge) : saturate(2.3 - nearestEdge);
    float alpha = edge * (visible > 0.5 ? 1.0 : HiddenAlpha + 0.1);
    if (covered)
        alpha = max(alpha, center.g > 0.5 ? 0.1 : 0.05);
    if (alpha <= 0.0)
        discard;
    const float3 color = primary > 0.5 ? SelectionColor.rgb : SelectionColor.rgb * 0.82;
    return float4(color, alpha);
}
