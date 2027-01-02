// Editor viewport lines: one instance per world-space segment, expanded to
// an anti-aliased screen-space capsule of constant pixel width. Occluded
// parts fade to HiddenAlpha unless the segment is always on top.

#include "EditorView.hlsli"

struct EditorLine
{
    float3 a;
    float  width; // pixels; negative = always on top
    float3 b;
    uint   color; // RGBA8, R in the low byte
};
StructuredBuffer<EditorLine> g_lines : register(t1);

struct VSOutput
{
    float4 pos   : SV_POSITION;
    nointerpolation float4 segment : TEXCOORD0; // endpoints in viewport pixels
    nointerpolation float4 color   : COLOR0;
    nointerpolation float2 style   : TEXCOORD1; // half width (px), on top
    float viewZ : TEXCOORD2;
};

float4 UnpackColor(uint c)
{
    return float4(c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF, c >> 24) / 255.0;
}

float2 ToPixels(float4 clip)
{
    return (clip.xy / clip.w * float2(0.5, -0.5) + 0.5) * ViewportSize;
}

VSOutput VS_Main(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    static const float2 k_corners[6] = {
        float2(0, -1), float2(1, -1), float2(1, 1),
        float2(0, -1), float2(1, 1),  float2(0, 1)
    };

    const EditorLine seg = g_lines[instanceId];
    float4 clipA = mul(float4(seg.a, 1.0), ViewProj);
    float4 clipB = mul(float4(seg.b, 1.0), ViewProj);
    float zA = dot(seg.a - Eye, Forward);
    float zB = dot(seg.b - Eye, Forward);

    VSOutput o = (VSOutput)0;
    // Behind the near plane where negative: depth is 1 on it.
    const float insideA = clipA.w - clipA.z, insideB = clipB.w - clipB.z;
    if (insideA < 0.0 && insideB < 0.0)
    {
        o.pos = float4(0.0, 0.0, -1.0, 1.0); // entirely in front of the near plane: clipped
        return o;
    }
    // Clip to the near plane so both endpoints project with w > 0.
    if (insideA < 0.0)
    {
        const float t = insideA / (insideA - insideB);
        clipA = lerp(clipA, clipB, t);
        zA = lerp(zA, zB, t);
    }
    else if (insideB < 0.0)
    {
        const float t = insideB / (insideB - insideA);
        clipB = lerp(clipB, clipA, t);
        zB = lerp(zB, zA, t);
    }

    const float2 pixelA = ToPixels(clipA);
    const float2 pixelB = ToPixels(clipB);
    const float  halfWidth = abs(seg.width) * 0.5;
    const float  extent = halfWidth + 1.0; // room for the anti-aliased rim and round caps
    float2 dir = pixelB - pixelA;
    const float len = length(dir);
    dir = len > 1e-4 ? dir / len : float2(1.0, 0.0);
    const float2 normal = float2(-dir.y, dir.x);

    const float2 corner = k_corners[vertexId];
    const bool   atB = corner.x > 0.5;
    const float4 clip = atB ? clipB : clipA;
    const float2 pixel = (atB ? pixelB + dir * extent : pixelA - dir * extent) + normal * (corner.y * extent);
    const float2 ndc = pixel / ViewportSize * float2(2.0, -2.0) + float2(-1.0, 1.0);

    // Keep the endpoint's w for perspective-correct viewZ; no depth buffer is
    // bound, so z only has to stay inside the clip volume.
    o.pos     = float4(ndc * clip.w, 0.5 * clip.w, clip.w);
    o.segment = float4(pixelA, pixelB);
    o.color   = UnpackColor(seg.color);
    o.style   = float2(halfWidth, seg.width < 0.0 ? 1.0 : 0.0);
    o.viewZ   = atB ? zB : zA;
    return o;
}

float4 PS_Main(VSOutput input) : SV_TARGET
{
    const float slope = fwidth(input.viewZ);
    const float2 p  = input.pos.xy;
    const float2 a  = input.segment.xy;
    const float2 ab = input.segment.zw - a;
    const float  t  = saturate(dot(p - a, ab) / max(dot(ab, ab), 1e-6));
    const float  distance = length(p - (a + ab * t));
    const float  coverage = saturate(input.style.x + 0.5 - distance);
    if (coverage <= 0.0)
        discard;

    float alpha = input.color.a * coverage;
    if (input.style.y < 0.5 && IsOccluded(p, input.viewZ, slope))
        alpha *= HiddenAlpha;
    return float4(input.color.rgb, alpha);
}
