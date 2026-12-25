// RaySceneView.hlsl: what the camera's rays hit, against the depth buffer (RayScene::DrawComparison).
#include "Fullscreen.hlsli"
#include "RayScene.hlsli"

cbuffer ViewCB : register(b0)
{
    row_major matrix InvView;
    row_major matrix InvProj;
    float DepthScale, DepthOffset; // depth = (z * scale + offset) / w
    float Orthographic;
    float Height;
};
Texture2D<float> g_depth : register(t0);

// A view space point under a pixel.
float3 Unproject(float2 ndc, float depth)
{
    const float4 p = mul(float4(ndc, depth, 1.0f), InvProj);
    return p.xyz / p.w;
}

float4 PS_Main(VSOutput input) : SV_TARGET
{
    const float2 ndc = float2(input.uv.x * 2.0f - 1.0f, 1.0f - input.uv.y * 2.0f);
    const float3 start = Unproject(ndc, 0.0f), end = Unproject(ndc, 1.0f);
    const float3 beside = normalize(Unproject(ndc + float2(0.0f, 2.0f / Height), 1.0f) - start);
    const float3 direction = normalize(end - start);
    RayDesc ray;
    ray.Origin    = mul(float4(start, 1.0f), InvView).xyz;
    ray.Direction = mul(direction, (float3x3)InvView);
    ray.TMin      = 0.0f;
    ray.TMax      = length(end - start);
    const RayHit hit = TraceNearest(ray, 0.0f, length(beside - direction));

    // Compared as distances from the camera plane, straight from the depth buffer.
    const float depth  = g_depth.Load(int3(int2(input.pos.xy), 0));
    const float raster = depth >= 1.0f ? end.z
                       : Orthographic > 0.5f ? (depth - DepthOffset) / DepthScale : DepthOffset / (depth - DepthScale);
    const float traced = hit.Distance < 0.0f ? end.z : start.z + direction.z * hit.Distance;
    const float tolerance = 0.01f + raster * 0.002f + raster * raster * 1e-5f;
    if (raster < traced - tolerance)
        return float4(1.0f, 0.0f, 0.0f, 1.0f);
    if (traced < raster - tolerance)
        return float4(1.0f, 1.0f, 0.0f, 1.0f);
    if (hit.Distance < 0.0f)
        return float4(0.02f, 0.03f, 0.05f, 1.0f);

    const RayPart part = g_rayParts[hit.Part];
    const uint3 v = RayTriangle(part, hit.Primitive);
    const float3 a = RayPosition(part, v.x);
    float3 n = cross(RayPosition(part, v.y) - a, RayPosition(part, v.z) - a);
    n = dot(n, n) > 0.0f ? normalize(mul((float3x3)hit.ToWorld, normalize(n))) : -ray.Direction;
    const float3 color = 0.35f + 0.65f * frac(float3(0.61803f, 0.41421f, 0.73205f) * float(hit.Part + 1));
    return float4(color * (0.2f + 0.8f * abs(dot(n, ray.Direction))), 1.0f);
}
