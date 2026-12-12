// Selection outline mask: selected meshes drawn position-only at viewport
// resolution (nearest selected surface wins through the mask's own depth).
// Output: r coverage, g visible (not behind scene geometry), b object id,
// a primary selection. EditorOutline.hlsl turns it into the outline.

#include "EditorView.hlsli"

cbuffer OutlineObjectCB : register(b1)
{
    row_major float4x4 World;
    float4 ObjectParams; // x object id (1..255) / 255, y primary
};

struct VSOutput
{
    float4 pos   : SV_POSITION;
    float  viewZ : TEXCOORD0;
};

VSOutput VS_Main(float3 position : POSITION)
{
    const float4 world = mul(float4(position, 1.0), World);
    VSOutput o;
    o.pos   = mul(world, ViewProj);
    o.viewZ = dot(world.xyz - Eye, Forward);
    return o;
}

float4 PS_Main(VSOutput input) : SV_TARGET
{
    const bool occluded = IsOccluded(input.pos.xy, input.viewZ, fwidth(input.viewZ));
    return float4(1.0, occluded ? 0.0 : 1.0, ObjectParams.x, ObjectParams.y);
}
