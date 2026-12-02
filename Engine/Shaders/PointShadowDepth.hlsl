// Point light omnidirectional shadow depth pass.
// Writes linear distance / LightFar into an R32_FLOAT cube face (colour target).
// Per-instance world matrices arrive in vertex slot 1 (WORLD0..3).
// Default permutation omits clip() so opaque draws keep hardware Early-Z enabled;
// SHADOW_ALPHA_TEST=1 adds UV transform + cutout clip().
#include "Billboard.hlsli"

cbuffer PointShadowCB : register(b0)
{
    row_major matrix ViewProj;  // cube face view-projection
    float3 LightPos;
    float  LightFar;
};

cbuffer ShadowMaterialCB : register(b1)
{
    float  AlphaCutoff;
    float  Billboard;   // 1: cylindrical billboard, the card turns toward Facing
    float  AlbedoUVSet; // 0..2 mesh UV set, 3 = world X/Z planar
    float  _pad;
    float4 Facing;      // w = 0: xyz world direction toward the light; w = 1: xyz light world position
    float4 AlbedoST;    // xy scale, zw offset
};

#if SHADOW_ALPHA_TEST
Texture2D    g_albedo      : register(t0);
SamplerState g_alphaSampler: register(s0);
#endif

struct VSIn
{
    float3 Position  : POSITION;
    float2 TexCoord  : TEXCOORD0;
    float2 TexCoord1 : TEXCOORD1;
    float2 TexCoord2 : TEXCOORD2;
    float4 World0    : WORLD0;
    float4 World1    : WORLD1;
    float4 World2    : WORLD2;
    float4 World3    : WORLD3;
};

struct VSOut
{
    float4 pos      : SV_POSITION;
    float3 worldPos : TEXCOORD0;
#if SHADOW_ALPHA_TEST
    float2 uv       : TEXCOORD1;
#endif
};

VSOut VS_Main(VSIn input)
{
    VSOut o;
    float4x4 worldMat = float4x4(input.World0, input.World1, input.World2, input.World3);
    float4 world = mul(float4(input.Position, 1.0f), worldMat);
    if (Billboard > 0.5f)
    {
        const float3 toward = Facing.w > 0.5f ? Facing.xyz - world.xyz : Facing.xyz;
        world.xyz = BillboardExpand(world.xyz, BillboardFacing(toward).right, input.TexCoord2);
    }
    o.worldPos = world.xyz;
    o.pos      = mul(world, ViewProj);
#if SHADOW_ALPHA_TEST
    float2 baseUV = AlbedoUVSet > 2.5f ? world.xz
                  : (AlbedoUVSet > 1.5f ? input.TexCoord2
                  : (AlbedoUVSet > 0.5f ? input.TexCoord1 : input.TexCoord));
    o.uv = baseUV * AlbedoST.xy + AlbedoST.zw;
#endif
    return o;
}

float PS_Main(VSOut input) : SV_Target0
{
#if SHADOW_ALPHA_TEST
    clip(g_albedo.SampleLevel(g_alphaSampler, input.uv, 0).a - AlphaCutoff);
#endif
    return length(input.worldPos - LightPos) / LightFar;
}
