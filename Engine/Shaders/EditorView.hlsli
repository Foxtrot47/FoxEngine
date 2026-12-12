// Shared view constants and scene-depth test of the editor viewport passes
// (EditorLines, EditorGrid, EditorOutlineMask, EditorOutline). They draw
// into the final LDR viewport image after post-processing with the camera's
// unjittered matrices; the scene depth is at render resolution and was
// written with the jittered projection.

cbuffer EditorViewCB : register(b0)
{
    row_major float4x4 ViewProj;
    row_major float4x4 InvViewProj;
    float3 Eye;          float HiddenAlpha;  // alpha multiplier of occluded parts
    float3 Forward;      float _viewPad;
    float4 DepthParams;                      // projection _33, _43, _34, _44
    float2 ViewportSize; float2 DepthSize;
    float4 GridParams;                       // base spacing, level fade, fade start, fade end
    float4 GridColor;
    float4 SelectionColor;
};

Texture2D<float> g_sceneDepth : register(t0);
SamplerState     g_pointClamp : register(s0);

// View-space z of a hardware depth value; one formula covers perspective
// (_34 = 1, _44 = 0) and orthographic (_34 = 0, _44 = 1) projections.
float LinearDepth(float d)
{
    return (DepthParams.y - d * DepthParams.w) / (d * DepthParams.z - DepthParams.x);
}

// True when a surface at viewZ lies behind the scene at this viewport pixel.
// The tolerance absorbs the jitter and the lower render resolution of the
// scene depth; slope is fwidth(viewZ) of the tested surface.
bool IsOccluded(float2 pixel, float viewZ, float slope)
{
    const float sceneZ = LinearDepth(g_sceneDepth.SampleLevel(g_pointClamp, pixel / ViewportSize, 0));
    const float texelScale = max(ViewportSize.x / max(DepthSize.x, 1.0), 1.0);
    const float tolerance = 0.02 + abs(viewZ) * 0.004 + slope * 2.0 * texelScale;
    return viewZ > sceneZ + tolerance;
}
