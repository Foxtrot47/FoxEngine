// Editor ground grid: a full-screen pass that intersects each pixel's view
// ray with the y = 0 plane and draws anti-aliased grid lines from the
// world-position derivatives. Three decimal levels crossfade with the camera
// height (GridParams.x base spacing, GridParams.y fade of the finest level),
// the grid fades out with distance and hides behind scene geometry. The X
// axis (z = 0) is red and the Z axis (x = 0) blue, as in Unreal.

#include "EditorView.hlsli"

struct VSOutput
{
    float4 pos : SV_POSITION;
    float2 ndc : TEXCOORD0;
};

VSOutput VS_Main(uint vertexId : SV_VertexID)
{
    const float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    VSOutput o;
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    o.ndc = o.pos.xy;
    return o;
}

// Coverage of the nearest grid line (cells of 1 unit in coord) widthPx wide.
float GridLines(float2 coord, float2 coordPerPixel, float widthPx)
{
    const float2 distancePx = abs(frac(coord - 0.5) - 0.5) / max(coordPerPixel, 1e-6);
    const float2 lines = saturate(widthPx * 0.5 + 0.5 - distancePx);
    return max(lines.x, lines.y);
}

// Fades a level out as its cells shrink to a few pixels (moire).
float CellFade(float spacing, float2 worldPerPixel)
{
    const float pixelsPerCell = spacing / max(max(worldPerPixel.x, worldPerPixel.y), 1e-6);
    return saturate((pixelsPerCell - 4.0) / 8.0);
}

float4 PS_Main(VSOutput input) : SV_TARGET
{
    const float4 nearH = mul(float4(input.ndc, 0.0, 1.0), InvViewProj);
    const float4 farH  = mul(float4(input.ndc, 1.0, 1.0), InvViewProj);
    const float3 rayNear = nearH.xyz / nearH.w;
    const float3 rayFar  = farH.xyz / farH.w;
    const float  denom = rayFar.y - rayNear.y;
    const float  t = abs(denom) > 1e-6 ? -rayNear.y / denom : -1.0;
    const float3 world = lerp(rayNear, rayFar, t);
    const float  viewZ = dot(world - Eye, Forward);

    // Derivatives before any discard.
    const float2 coord = world.xz;
    const float2 worldPerPixel = fwidth(coord);
    const float  slope = fwidth(viewZ);

    if (t < 0.0 || t > 1.0)
        discard;
    if (IsOccluded(input.pos.xy, viewZ, slope))
        discard;

    const float spacing0 = GridParams.x;
    const float spacing1 = spacing0 * 10.0;
    const float spacing2 = spacing0 * 100.0;
    const float levelFade = GridParams.y;
    const float minorAlpha = 0.35;
    const float majorAlpha = 0.7;

    const float line0 = GridLines(coord / spacing0, worldPerPixel / spacing0, 1.0) * CellFade(spacing0, worldPerPixel);
    const float line1 = GridLines(coord / spacing1, worldPerPixel / spacing1, 1.0) * CellFade(spacing1, worldPerPixel);
    const float line2 = GridLines(coord / spacing2, worldPerPixel / spacing2, 1.0) * CellFade(spacing2, worldPerPixel);
    // Level k sits at rank k - levelFade: the finest fades out, the next
    // dims toward minor, and coarser levels (a subset of its lines) stay major.
    float alpha = line0 * minorAlpha * (1.0 - levelFade);
    alpha = max(alpha, line1 * lerp(minorAlpha, majorAlpha, 1.0 - levelFade));
    alpha = max(alpha, line2 * majorAlpha);
    alpha *= GridColor.a;
    float3 color = GridColor.rgb;

    const float2 axisPx = abs(coord) / max(worldPerPixel, 1e-6);
    const float  axisX = saturate(1.5 - axisPx.y); // the X axis runs along z = 0
    const float  axisZ = saturate(1.5 - axisPx.x);
    if (axisX > 0.0)
    {
        color = lerp(color, float3(0.86, 0.22, 0.2), axisX);
        alpha = max(alpha, axisX * 0.9);
    }
    if (axisZ > 0.0)
    {
        color = lerp(color, float3(0.2, 0.42, 0.95), axisZ);
        alpha = max(alpha, axisZ * 0.9);
    }

    const float distance = length(world.xz - Eye.xz);
    alpha *= 1.0 - smoothstep(GridParams.z, GridParams.w, distance);
    if (alpha <= 0.002)
        discard;
    return float4(color, alpha);
}
