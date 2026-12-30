// Basic.hlsl — forward PBR + equirectangular IBL + directional/point shadows.
// Registers: b0=TransformCB, b1=LightCB, b2=PointLightCB, b3=MaterialCB, b4=ForwardShadowCB,
//            b9=ReflectionProbeCB; VS t29=instance buffer (instanced draws)
//            t0=albedo, t1=roughness, t2=normal, t3=shadowMap, t4=sky(IBL), t5-t6=pointShadow, t7=metallic,
//            t13=occlusion, t14=detail albedo, t15=detail normal,
//            FOX_TERRAIN only: t16-t19=layer albedo A-D, t20=splat, t21=overlay, t22-t25=layer normal A-D,
//            t26=clearcoat, t27=clearcoat roughness, t28=reflection probe array,
//            t30=projected decals, t31=decal albedo array, t32=decal normal array,
//            t33=cabin SDF, t34/t35=far sun shadow maps (b8, FarSunShadow.hlsli)
//            s0=sampler, s1=shadowSampler(cmp), s2=cubeSampler, s3=decal sampler (clamp)
// FOX_TERRAIN=1 (layered terrain permutation) replaces albedo, roughness and normal sampling.
// VS reads b1 (CameraPos) and b3 (ExtraParams) for cylindrical billboards.

#ifndef FOX_TERRAIN
#define FOX_TERRAIN 0
#endif

#include "Billboard.hlsli"

cbuffer TransformCB : register(b0)
{
    row_major matrix Model;
    row_major matrix View;
    row_major matrix Projection;
    row_major matrix PrevModel;         // last frame's model matrix
    row_major matrix ViewProjNoJitter;  // current frame, no TAA jitter
    row_major matrix PrevViewProj;      // last frame, no TAA jitter
    uint  InstanceBase;                 // first g_instances element of an instanced draw
    uint  UseInstances;                 // 1: Model/PrevModel come from g_instances
    uint2 DecalMask;                    // g_decals to shade: bit i of x = decal i, of y = decal 32 + i
};

// Per-instance transforms of instanced draws (ForwardPipeline::InstanceData).
struct InstanceData
{
    row_major matrix Model;
    row_major matrix PrevModel;
};
StructuredBuffer<InstanceData> g_instances : register(t29);

cbuffer LightCB : register(b1)
{
    float3 LightDir;      float  IBLIntensity;
    float3 LightColor;    float  DiffuseIBLSaturation;
    float3 CameraPos;     float  DebugLightMode;  // 0=normal, 1=force lit, 2=show NdotL
    row_major matrix LightViewProj;
};

struct PointLight
{
    float3 Position; float Radius;
    float3 Color;    float _pad;
    int4   ShadowTiles0; // faces 0..3 (+X, -X, +Y, -Y), -1 = unshadowed
    int4   ShadowTiles1; // x,y = faces 4..5 (+Z, -Z), zw unused
};
cbuffer PointLightCB : register(b2)
{
    PointLight PointLights[8];
    int        NumPointLights;
    int3       _plpad;
};

cbuffer MaterialCB : register(b3)
{
    float3 AlbedoTint;  float  RoughnessScale;
    float  Metallic;    float  Unlit;  float  DebugShadow;  float  AlphaCutoff;
    float  EmissiveIntensity;  float3 EmissiveColor;
    // Workflow: 0 = separate maps (t1.r rough, t7.r metal),
    //            1 = packed MR (t1 = x, roughness, metallic),
    //            2 = spec/gloss (t1.rgb specular color, t1.a glossiness)
    float  Workflow;    float  GlossinessFactor;  float ReceiveShadows; float OcclusionStrength;
    // Per-slot UV set and tiling, slots: 0 albedo, 1 normal, 2 roughness (and t7 metallic),
    // 3 emissive, 4 occlusion, 5 detail albedo, 6 detail normal.
    float4 SlotST[7];   // xy scale, zw offset: uv * scale + offset
    float4 SlotUVA;     // UV set (0..2 = TEXCOORD0..2, 3 = world X/Z) of slots 0-3
    float4 SlotUVB;     // UV set of slots 4-6, w = DetailNormalStrength
    float4 SlotFlags;   // x hasOcclusion, y hasDetailAlbedo, z hasDetailNormal, w occlusionChannel (0 R, 1 G)
    float4 TintParams;  // x = vertex tint mode (0 none, 1 multiply, 2 albedoAlphaMask), y = detail albedo mode (0 overlay, 1 multiply, 2 alphaBlend), z = detail albedo strength, w = overlay neutral scale (1 / neutral)
    float4 TerrainScale;   // uv scale of terrain layers A-D
    float4 TerrainParams;  // x layerCount, y albedoAlphaIsRoughness, z overlayStrength, w overlay uvSet
    float4 TerrainParams2; // x splat uvSet, y uv sets of layers A-D (2 bits each, 3 = world X/Z)
    float4 TerrainST;      // xy splat uv scale, zw overlay uv scale
    float4 Clearcoat;      // x factor, y roughness, z maskFromAlbedoAlpha, w hasTextures bitmask (1 coat, 2 rough)
    float4 ClearcoatST[2]; // 0 coat, 1 coat roughness: xy scale, zw offset
    float4 ClearcoatUV;    // x coat uv set, y coat-roughness uv set
    float4 ExtraParams; // x = 1 cylindrical billboard (VS: TexCoord2 is the card offset), y emissive exposure weight, z = 1 inside a cabin (CabinCB), w = 1 water
};

// Per-frame forward parameters.
cbuffer ForwardShadowCB : register(b4)
{
    float FrameIndex;         // dither animation step for cutout coverage
    float CutoutDitherWidth;  // 0 disables the dithered cutout threshold
    float PreExposure;        // lit output = radiance * PreExposure (ToneMap pre-exposure)
    float EnvDecode;          // 1 / storage scale of the global IBL maps (t4, t10)
    float SelfLitRefExposure; // emissive exposure weighting starts above this exposure
    float Time;               // s, moves water
    float2 _forwardShadowPad;
};

struct SpotLightEntry
{
    float3 Position;   float  Range;
    float3 Direction;  float  OuterCos;
    float3 Color;      float  InnerCos;
    float  ShadowBias; int    ShadowTile; float2 _pad;
};

cbuffer SpotLightCB : register(b5)
{
    SpotLightEntry SpotLights[8];
    int NumSpotLights;
    float3 _spotPad;
};

cbuffer CSMCB : register(b6)
{
    row_major matrix CascadeVP[4];
    float4 CascadeSplits;      // view-space far Z for cascades 0..3
    float4 CascadeTexel;       // world-space texel size per cascade
    float4 CascadeDepthScale;  // 1 / ortho Z range per cascade
    float4 CascadeInfo;        // x=invRes, y=fadeStart, z=fadeEnd, w=ditherBlend
};

cbuffer PlanarReflectionCB : register(b7)
{
    row_major matrix ReflectionViewProj;
    float PlaneY;
    float PlanarStrength;
    float PlanarEnabled;
    float ClipEnabled;
};

// Box-projected reflection probes (ReflectionProbes): GGX-prefiltered equirect slices.
cbuffer ReflectionProbeCB : register(b9)
{
    float4 ProbeCenter[8];
    float4 ProbeExtents[8];  // xyz half extents, w blendDistance
    float4 ProbeInfo;        // x count, y mip count, z radiance scale (sky now / at capture)
};

// The vehicle cabin in view (CabinOcclusion): distance to its shell, windows open.
cbuffer CabinCB : register(b10)
{
    row_major matrix WorldToCabin; // world -> volume uvw; all zero without a cabin
    float CabinRange;              // m at the texel value 1
    float3 _cabinPad;
};

// Unified Reversed-Z local shadow atlas tile metadata (LocalShadowAtlas::TileGPU).
struct LocalShadowTile
{
    row_major matrix ViewProj;
    float4 UvRect;     // xy = offset, zw = scale in [0, 1] atlas
    float4 ClampedUv;  // xy = min UV, zw = max UV (inset for PCF)
    float4 BiasParams; // x = normalBiasPerDist, y = depthBias, z = invAtlasRes, w = tileRes
};

Texture2D                      g_albedo             : register(t0);
Texture2D                      g_roughness          : register(t1);
Texture2D                      g_normal             : register(t2);
Texture2DArray                 g_shadowMap          : register(t3);  // CSM cascade array
Texture2D                      g_irradiance         : register(t4);
Texture2D                      g_localShadowAtlas   : register(t5);  // Unified Reversed-Z local shadow atlas
StructuredBuffer<LocalShadowTile> g_localShadowTiles : register(t6); // Local shadow tile metadata
Texture2D                      g_metallic           : register(t7);  // metallic map (R channel)
Texture2DArray                 g_probeIrradiance    : register(t8);  // local diffuse irradiance per probe
Texture2D                      g_emissive           : register(t9);  // emissive map
Texture2D                      g_prefilteredEnv     : register(t10);
Texture2D                      g_brdfLut            : register(t11);
Texture2D                      g_planarReflection   : register(t12);
Texture2D                      g_occlusion          : register(t13);
Texture2D                      g_detailAlbedo       : register(t14);
Texture2D                      g_detailNormal       : register(t15);
#if FOX_TERRAIN
Texture2D                      g_terrainAlbedo0     : register(t16);
Texture2D                      g_terrainAlbedo1     : register(t17);
Texture2D                      g_terrainAlbedo2     : register(t18);
Texture2D                      g_terrainAlbedo3     : register(t19);
Texture2D                      g_terrainSplat       : register(t20);
Texture2D                      g_terrainOverlay     : register(t21);
Texture2D                      g_terrainNormal0     : register(t22);
Texture2D                      g_terrainNormal1     : register(t23);
Texture2D                      g_terrainNormal2     : register(t24);
Texture2D                      g_terrainNormal3     : register(t25);
#endif
Texture2D                      g_clearcoat          : register(t26);
Texture2D                      g_clearcoatRoughness : register(t27);
Texture2DArray                 g_reflectionProbes   : register(t28);
SamplerState                   g_sampler            : register(s0);
SamplerComparisonState         g_shadowSampler      : register(s1);  // CSM LESS_EQUAL
#define FAR_SUN_NEAR_REG t34
#define FAR_SUN_WIDE_REG t35
#define FAR_SUN_SAMPLER  g_shadowSampler
#include "FarSunShadow.hlsli"
SamplerComparisonState         g_localShadowSampler : register(s2);  // Local atlas Reversed-Z GREATER_EQUAL

// Projected box decals (DecalRenderer::DecalGPU): the unit box [-0.5, 0.5]^3 of
// WorldToDecal projects along -AxisY; u = x + 0.5, v = 0.5 - z.
struct DecalData
{
    row_major float4x4 WorldToDecal;
    float3 AxisX;  float AngleFadeScale; // receiver fade = saturate(dot(n, AxisY) * scale + bias)
    float3 AxisY;  float AngleFadeBias;
    float3 AxisZ;  float Opacity;
    float3 Color;  float Roughness;
    float  Metallic; float NormalStrength; int AlbedoSlice; int NormalSlice; // slice -1 = none
    uint   Flags;  float3 _decalPad;     // 1 affect albedo, 2 affect roughness/metallic
};
Texture3D                      g_cabinDistance      : register(t33);
StructuredBuffer<DecalData>    g_decals             : register(t30);
Texture2DArray                 g_decalAlbedo        : register(t31);
Texture2DArray                 g_decalNormal        : register(t32);
SamplerState                   g_decalSampler       : register(s3);

struct VSIn
{
    float3 Position  : POSITION;
    float3 Normal    : NORMAL;
    float2 TexCoord  : TEXCOORD;
    float3 Tangent   : TANGENT;
    float3 Bitangent : BINORMAL;
    float2 TexCoord1 : TEXCOORD1;
    float2 TexCoord2 : TEXCOORD2;
    float4 Color     : COLOR0;
    uint   InstanceID : SV_InstanceID;
};

struct PSIn
{
    float4 Position  : SV_POSITION;
    float3 WorldPos  : TEXCOORD1;
    float2 TexCoord  : TEXCOORD0;
    float3 T         : TEXCOORD2;
    float3 B         : TEXCOORD3;
    float3 N         : TEXCOORD4;
    float  ViewZ     : TEXCOORD5;
    float4 CurrClip  : TEXCOORD6;  // jitter-free clip pos, current frame
    float4 PrevClip  : TEXCOORD7;  // jitter-free clip pos, last frame
    float2 TexCoord1 : TEXCOORD8;
    float2 TexCoord2 : TEXCOORD9;
    float4 Color     : COLOR0;
};

PSIn VS_Main(VSIn input)
{
    PSIn o;
    float4x4 model = Model, prevModel = PrevModel;
    if (UseInstances != 0)
    {
        const InstanceData instance = g_instances[InstanceBase + input.InstanceID];
        model     = instance.Model;
        prevModel = instance.PrevModel;
    }
    float4 world     = mul(float4(input.Position, 1.0f), model);
    float4 prevWorld = mul(float4(input.Position, 1.0f), prevModel);
    float3x3 m3      = (float3x3)model;
    if (ExtraParams.x > 0.5f)
    {
        // Turn the card about +Y toward the camera; last frame's base uses this frame's facing.
        const BillboardFrame frame = BillboardFacing(CameraPos - world.xyz);
        const float2 offset = input.TexCoord2;
        world.xyz     = BillboardExpand(world.xyz, frame.right, offset);
        prevWorld.xyz = BillboardExpand(prevWorld.xyz, frame.right, offset);
        o.T = frame.right;
        o.B = float3(0.0f, 1.0f, 0.0f);
        // Rounded canopy normal, so cards facing away from the sun are not black.
        o.N = normalize(frame.f + 0.6f * (frame.right * sign(offset.x) +
                                          float3(0.0f, offset.y > 0.0f ? 1.0f : -1.0f, 0.0f)));
    }
    else
    {
        o.T = normalize(mul(input.Tangent,   m3));
        o.B = normalize(mul(input.Bitangent, m3));
        // Normals go by the cofactor matrix, which keeps them square to unevenly scaled surfaces.
        o.N = normalize(mul(input.Normal, float3x3(cross(m3[1], m3[2]), cross(m3[2], m3[0]), cross(m3[0], m3[1]))));
    }
    o.WorldPos   = world.xyz;
    float4 viewPos = mul(world, View);
    o.ViewZ      = viewPos.z;
    o.Position   = mul(viewPos, Projection);
    o.CurrClip   = mul(world, ViewProjNoJitter);
    o.PrevClip   = mul(prevWorld, PrevViewProj);
    o.TexCoord   = input.TexCoord;
    o.TexCoord1  = input.TexCoord1;
    o.TexCoord2  = input.TexCoord2;
    o.Color      = input.Color;
    return o;
}

// ---- PBR helpers ----

static const float PI = 3.14159265359f;

float NDF_GGX(float NdotH, float roughness)
{
    float a  = roughness * roughness;
    float a2 = a * a;
    float d  = NdotH * NdotH * (a2 - 1.0f) + 1.0f;
    return a2 / max(PI * d * d, 1e-5f);
}

float G_SchlickGGX(float NdotX, float roughness)
{
    float r = roughness + 1.0f;
    float k = (r * r) / 8.0f;
    return NdotX / max(NdotX * (1.0f - k) + k, 1e-5f);
}

float3 F_Schlick(float cosTheta, float3 F0)
{
    return F0 + (1.0f - F0) * pow(saturate(1.0f - cosTheta), 5.0f);
}

float3 F_SchlickRoughness(float cosTheta, float3 F0, float roughness)
{
    float3 r = max(float3(1.0f - roughness, 1.0f - roughness, 1.0f - roughness), F0);
    return F0 + (r - F0) * pow(saturate(1.0f - cosTheta), 5.0f);
}

// Cook-Torrance BRDF times NdotL (ready to multiply by lightColor).
float3 CookTorrance(float3 N, float3 V, float3 L,
                    float3 albedo, float roughness, float metallic, float3 F0)
{
    float3 H    = normalize(L + V);
    float NdotV = max(dot(N, V), 1e-4f);
    float NdotL = max(dot(N, L), 0.0f);
    float NdotH = max(dot(N, H), 0.0f);
    float VdotH = max(dot(V, H), 0.0f);

    float  D = NDF_GGX(NdotH, roughness);
    float  G = G_SchlickGGX(NdotV, roughness) * G_SchlickGGX(NdotL, roughness);
    float3 F = F_Schlick(VdotH, F0);

    float3 spec = D * G * F / max(4.0f * NdotV * NdotL, 1e-5f);
    float3 kD   = (1.0f - F) * (1.0f - metallic);
    return (kD * albedo / PI + spec) * NdotL;
}

// Clearcoat dielectric specular lobe (F0 = 0.04) times NdotL.
float ClearcoatSpecular(float3 Nv, float3 V, float3 L, float coatRough)
{
    float NdotL = dot(Nv, L);
    if (NdotL <= 0.0f)
        return 0.0f;
    float3 Hsum  = L + V;
    float  Hlen2 = dot(Hsum, Hsum);
    float3 H     = Hlen2 > 1e-8f ? Hsum * rsqrt(Hlen2) : Nv;
    float NdotV  = max(dot(Nv, V), 1e-4f);
    float NdotH  = saturate(dot(Nv, H));
    float VdotH  = saturate(dot(V, H));

    float a  = coatRough * coatRough;
    float a2 = a * a;
    float oneMinusNdotH2 = 1.0f - NdotH * NdotH;
    float d  = NdotH * NdotH * a2 + oneMinusNdotH2;
    float D  = a2 / max(PI * d * d, 1e-12f);

    float r  = coatRough + 1.0f;
    float k  = (r * r) / 8.0f;
    float gv = max(NdotV * (1.0f - k) + k, 1e-5f);
    float gl = max(NdotL * (1.0f - k) + k, 1e-5f);
    float Vis = 0.25f / (gv * gl);

    float F  = 0.04f + 0.96f * pow(1.0f - VdotH, 5.0f);
    return D * Vis * F * NdotL;
}

// ---- IBL helpers ----

float2 DirToEnvUV(float3 dir)
{
    return float2(atan2(dir.z, dir.x) * (0.5f / PI) + 0.5f,
                  0.5f - asin(clamp(dir.y, -1.0f, 1.0f)) / PI);
}

// Environment specular for reflection direction R at worldPos: probes whose box contains
// the pixel are sampled with a box-projected (parallax-corrected) direction and weighted by
// saturate(distance inside the box / blendDistance); weights above 1 are normalised and
// the remainder (1 - sum) comes from the global prefiltered map.
float3 SampleSpecularEnv(float3 R, float3 worldPos, float roughness)
{
    float envW, envH, envMips;
    g_prefilteredEnv.GetDimensions(0, envW, envH, envMips);
    float3 envColor = g_prefilteredEnv.SampleLevel(
        g_sampler, DirToEnvUV(R), roughness * (envMips - 1.0f)).rgb * EnvDecode;

    int probeCount = (int)ProbeInfo.x;
    if (probeCount > 0)
    {
        float3 probeSum  = 0.0f;
        float  weightSum = 0.0f;
        float  probeLod  = roughness * (ProbeInfo.y - 1.0f);
        float3 safeR     = float3(abs(R.x) > 1e-6f ? R.x : 1e-6f,
                                  abs(R.y) > 1e-6f ? R.y : 1e-6f,
                                  abs(R.z) > 1e-6f ? R.z : 1e-6f);
        [loop] for (int p = 0; p < probeCount; ++p)
        {
            float3 center  = ProbeCenter[p].xyz;
            float3 extents = ProbeExtents[p].xyz;
            float3 inside  = extents - abs(worldPos - center);
            float  margin  = min(inside.x, min(inside.y, inside.z));
            if (margin <= 0.0f)
                continue;
            float w = saturate(margin / max(ProbeExtents[p].w, 1e-3f));
            // Ray from worldPos along R to the probe box, then the direction from its centre.
            float3 tA   = (center + extents - worldPos) / safeR;
            float3 tB   = (center - extents - worldPos) / safeR;
            float3 tFar = max(tA, tB);
            float  t    = min(tFar.x, min(tFar.y, tFar.z));
            float3 dir  = worldPos + R * t - center;
            probeSum  += w * g_reflectionProbes.SampleLevel(
                g_sampler, float3(DirToEnvUV(dir), (float)p), probeLod).rgb;
            weightSum += w;
        }
        if (weightSum > 1.0f)
        {
            probeSum /= weightSum;
            weightSum = 1.0f;
        }
        envColor = probeSum * ProbeInfo.z + (1.0f - weightSum) * envColor;
    }
    if (PlanarEnabled > 0.5f)
    {
        float4 reflectedClip = mul(float4(worldPos, 1.0f), ReflectionViewProj);
        float2 reflectedUV = float2(reflectedClip.x / reflectedClip.w * 0.5f + 0.5f,
                                    -reflectedClip.y / reflectedClip.w * 0.5f + 0.5f);
        float2 edge = smoothstep(0.0f, 0.04f, reflectedUV) *
                      (1.0f - smoothstep(0.96f, 1.0f, reflectedUV));
        float confidence = edge.x * edge.y * saturate(PlanarStrength);
        float planarW, planarH, planarMips;
        g_planarReflection.GetDimensions(0, planarW, planarH, planarMips);
        // Rendered this frame, already pre-exposed.
        float3 planar = g_planarReflection.SampleLevel(
            g_sampler, reflectedUV, roughness * (planarMips - 1.0f)).rgb / max(PreExposure, 1e-8f);
        envColor = lerp(envColor, planar, confidence);
    }
    return envColor;
}

// Global irradiance blended with probe irradiance slices, weighted like the specular probes.
float3 SampleDiffuseEnv(float3 N, float3 worldPos)
{
    float2 uv = DirToEnvUV(N);
    float3 irradiance = g_irradiance.SampleLevel(g_sampler, uv, 0).rgb * EnvDecode;

    int probeCount = (int)ProbeInfo.x;
    if (probeCount > 0)
    {
        float3 probeSum  = 0.0f;
        float  weightSum = 0.0f;
        [loop] for (int p = 0; p < probeCount; ++p)
        {
            float3 center  = ProbeCenter[p].xyz;
            float3 extents = ProbeExtents[p].xyz;
            float3 inside  = extents - abs(worldPos - center);
            float  margin  = min(inside.x, min(inside.y, inside.z));
            if (margin <= 0.0f)
                continue;
            float w = saturate(margin / max(ProbeExtents[p].w, 1e-3f));
            probeSum  += w * g_probeIrradiance.SampleLevel(
                g_sampler, float3(uv, (float)p), 0).rgb;
            weightSum += w;
        }
        if (weightSum > 1.0f)
        {
            probeSum /= weightSum;
            weightSum = 1.0f;
        }
        irradiance = probeSum * ProbeInfo.z + (1.0f - weightSum) * irradiance;
    }
    return irradiance;
}

// Light bounced around the cabin, which the sky's irradiance alone lacks: matched to the
// shaded roof, pillars and shell of reference cockpits in daylight.
static const float CABIN_FILL       = 2.0f;
static const float CABIN_REFLECTION = 0.2f; // of a surface that reflects no window

// Share of a cone of light from outside the cabin that reaches the point through
// the windows: a march through the shell's distance field. 1 outside the volume.
float CabinVisibility(float3 origin, float3 dir, float coneTan)
{
    float visibility = 1.0f;
    float t = 0.08f;
    [loop] for (int i = 0; i < 14; ++i)
    {
        float3 uvw = mul(float4(origin + dir * t, 1.0f), WorldToCabin).xyz;
        if (any(uvw <= 0.0f) || any(uvw >= 1.0f))
            break;
        float d = g_cabinDistance.SampleLevel(g_decalSampler, uvw, 0).r * CabinRange;
        // Half a voxel of slack: the shell is thinner than the grid.
        visibility = min(visibility, saturate((d - 0.025f) / (coneTan * t)));
        if (visibility < 0.01f)
            break;
        t += max(d, 0.04f);
    }
    return visibility;
}

// IBL ambient:
//   Diffuse  — global + local probe cosine-convolved irradiance.
//   Specular — split-sum approximation: prefiltered env × BRDF(NdotV, roughness).
float3 IBL(float3 N, float3 V, float3 worldPos, float3 albedo,
           float roughness, float metallic, float3 F0)
{
    float NdotV = max(dot(N, V), 0.0f);
    float3 F    = F_SchlickRoughness(NdotV, F0, roughness);
    float3 kD   = (1.0f - F) * (1.0f - metallic);

    float3 irradiance = SampleDiffuseEnv(N, worldPos);
    float irradianceLuma = dot(irradiance, float3(0.2126f, 0.7152f, 0.0722f));
    irradiance = lerp(irradianceLuma.xxx, irradiance, saturate(DiffuseIBLSaturation));
    float3 diffuse    = kD * irradiance * albedo * IBLIntensity;

    // Specular: prefiltered env at roughness-scaled LOD × split-sum BRDF approximation.
    float3 R        = reflect(-V, N);
    float3 envColor = SampleSpecularEnv(R, worldPos, roughness);

    float2 brdf = g_brdfLut.SampleLevel(
        g_sampler, float2(NdotV, 1.0f - roughness), 0).rg;

    float3 specular = envColor * (F0 * brdf.x + brdf.y) * IBLIntensity;

    // The interior's baked occlusion maps shade the diffuse part.
    if (ExtraParams.z > 0.5f)
    {
        diffuse  *= CABIN_FILL;
        specular *= lerp(CABIN_REFLECTION, 1.0f,
                         CabinVisibility(worldPos + N * 0.04f, R, lerp(0.15f, 0.8f, roughness)));
    }
    return diffuse + specular;
}

float3 ClearcoatIBL(float3 Nv, float3 V, float3 worldPos, float coatRough)
{
    float  NdotV    = max(dot(Nv, V), 0.0f);
    float3 R        = reflect(-V, Nv);
    float3 envColor = SampleSpecularEnv(R, worldPos, coatRough);
    float2 brdf     = g_brdfLut.SampleLevel(
        g_sampler, float2(NdotV, 1.0f - coatRough), 0).rg;
    return envColor * (0.04f * brdf.x + brdf.y) * IBLIntensity;
}

// ---- PS ----

struct PSOut
{
    float4 color    : SV_TARGET0;
    float4 normal   : SV_TARGET1;  // view-space normal (xyz) + roughness (w)
    float2 velocity : SV_TARGET2;  // UV-space motion, current - previous
};

float2 ComputeVelocity(float4 currClip, float4 prevClip)
{
    float2 currNDC = currClip.xy / currClip.w;
    float2 prevNDC = prevClip.xy / prevClip.w;
    return (currNDC - prevNDC) * float2(0.5f, -0.5f);
}

// MaterialCB slot indices (SlotST / SlotUVA / SlotUVB order).
static const int SLOT_ALBEDO        = 0;
static const int SLOT_NORMAL        = 1;
static const int SLOT_ROUGHNESS     = 2;
static const int SLOT_EMISSIVE      = 3;
static const int SLOT_OCCLUSION     = 4;
static const int SLOT_DETAIL_ALBEDO = 5;
static const int SLOT_DETAIL_NORMAL = 6;

// Vertex UV set 0..2 (TEXCOORD0..2), or 3 = world planar (WorldPos.xz).
float2 SetUV(float set, PSIn i)
{
    return set > 2.5f ? i.WorldPos.xz
         : (set > 1.5f ? i.TexCoord2 : (set > 0.5f ? i.TexCoord1 : i.TexCoord));
}

// Texture coordinate of one material slot: its UV set, then uv * scale + offset.
float2 SlotUV(int slot, PSIn i)
{
    float set = (slot < 4 ? SlotUVA : SlotUVB)[slot & 3];
    return SetUV(set, i) * SlotST[slot].xy + SlotST[slot].zw;
}

// Sampling a tangent-space normal map (RG, reconstructed Z).
float3 SampleTangentNormal(Texture2D map, float2 uv)
{
    float2 rg = map.Sample(g_sampler, uv).rg * 2.0f - 1.0f;
    return float3(rg, sqrt(saturate(1.0f - dot(rg, rg))));
}

// Interleaved gradient noise in [0, 1) (Jimenez 2014), used to dither the
// cutout threshold so coverage resolves stably under TAA/FSR.
float InterleavedGradientNoise(float2 p)
{
    return frac(52.9829189f * frac(dot(p, float2(0.06711056f, 0.00583715f))));
}

// Water: four sizes of the normal map's waves drift over world X/Z in different directions.
// Waves smaller than a pixel become roughness, so far water keeps a broad sun glitter
// instead of turning into a mirror.
void SampleWater(float3 worldPos, out float3 N, inout float roughness)
{
    static const float3 LAYERS[4] = { // x tiles per metre, yz drift in m/s
        float3(0.29f, 0.35f, 0.22f), float3(0.17f, -0.28f, 0.31f),
        float3(0.043f, 0.8f, -0.35f), float3(0.011f, -0.6f, -1.1f) };
    static const float SLOPE[4] = { 0.10f, 0.10f, 0.09f, 0.06f };

    const float footprint = max(length(ddx(worldPos.xz)), length(ddy(worldPos.xz)));
    float2 slope = 0.0f;
    float  lost  = 0.0f;
    [unroll] for (int i = 0; i < 4; ++i)
    {
        const float2 uv = (worldPos.xz + LAYERS[i].yz * Time) * LAYERS[i].x;
        slope += (g_normal.Sample(g_sampler, uv).rg * 2.0f - 1.0f) * SLOPE[i];
        lost  += SLOPE[i] * SLOPE[i] * saturate(footprint * LAYERS[i].x * 4.0f);
    }
    N = normalize(float3(slope.x, 1.0f, slope.y));
    roughness = sqrt(saturate(roughness * roughness + 0.5f * sqrt(lost)));
}

#if FOX_TERRAIN
// Texture coordinate of layer `index`: its UV set (TerrainParams2.y) * TerrainScale.
float2 TerrainUV(uint index, PSIn i)
{
    return SetUV((float)(((uint)TerrainParams2.y >> (2u * index)) & 3u), i) * TerrainScale[index];
}

// Layered terrain: layer i tiles world X/Z or a UV set (TerrainUV); the result starts at
// layer A and lerps toward B, C, D by the splat's R, G, B. Tangent-space layer normals
// blend with the same weights and are UDN-applied onto the vertex TBN. The overlay
// multiplies the colour: w = strength * overlay.a, rgb *= 1 - w + w * overlay.rgb.
void SampleTerrain(PSIn i, out float4 albedo, out float3 normalTS)
{
    float2 uv = TerrainUV(0, i);
    albedo    = g_terrainAlbedo0.Sample(g_sampler, uv);
    float3 n  = SampleTangentNormal(g_terrainNormal0, uv);
    if (TerrainParams.x > 1.5f)
    {
        float3 splat = g_terrainSplat.Sample(g_sampler, SetUV(TerrainParams2.x, i) * TerrainST.xy).rgb;
        uv     = TerrainUV(1, i);
        albedo = lerp(albedo, g_terrainAlbedo1.Sample(g_sampler, uv), splat.r);
        n      = lerp(n, SampleTangentNormal(g_terrainNormal1, uv), splat.r);
        if (TerrainParams.x > 2.5f)
        {
            uv     = TerrainUV(2, i);
            albedo = lerp(albedo, g_terrainAlbedo2.Sample(g_sampler, uv), splat.g);
            n      = lerp(n, SampleTangentNormal(g_terrainNormal2, uv), splat.g);
        }
        if (TerrainParams.x > 3.5f)
        {
            uv     = TerrainUV(3, i);
            albedo = lerp(albedo, g_terrainAlbedo3.Sample(g_sampler, uv), splat.b);
            n      = lerp(n, SampleTangentNormal(g_terrainNormal3, uv), splat.b);
        }
    }
    if (TerrainParams.z > 0.0f)
    {
        float4 overlay = g_terrainOverlay.Sample(g_sampler, SetUV(TerrainParams.w, i) * TerrainST.zw);
        float  w       = TerrainParams.z * overlay.a;
        albedo.rgb    *= 1.0f - w + w * overlay.rgb;
    }
    normalTS = normalize(n);
}
#endif

// 8-tap temporal IGN-rotated Vogel disk PCF for one directional shadow cascade.
// Uses isotropic normal-offset + Z-normalized bias (replaces fixed NDC bias and 3x3 grid).
// `valid` turns false when the point lies outside the cascade (the result is then 1).
float SampleCascadeVogelPCF(int cascade, float3 worldPos, float3 gN, float NdotLg, float rotAngle,
                            inout bool valid)
{
    float normalOffset = CascadeTexel[cascade] * (1.25f * (1.0f - NdotLg) + 0.35f);
    float3 samplePos   = worldPos + gN * normalOffset;

    float4 sc   = mul(float4(samplePos, 1.0f), CascadeVP[cascade]);
    float3 ndc  = sc.xyz / sc.w;
    float2 uv   = float2(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
    float  zBias = (CascadeTexel[cascade] * 0.5f) * CascadeDepthScale[cascade];
    float  dref = ndc.z - zBias;

    if (saturate(uv.x) != uv.x || saturate(uv.y) != uv.y || dref >= 1.0f)
    {
        valid = false;
        return 1.0f;
    }
    // Receivers clamped before the near plane stay lit unless occluded at z=0.
    dref = max(dref, 0.0f);

    const float filterRadius = 1.75f * CascadeInfo.x;
    const float goldenAngle  = 2.39996323f;
    float sum = 0.0f;
    [unroll] for (int i = 0; i < 8; ++i)
    {
        float r     = sqrt(((float)i + 0.5f) * 0.125f) * filterRadius;
        float theta = (float)i * goldenAngle + rotAngle;
        float2 off  = float2(cos(theta), sin(theta)) * r;
        sum += g_shadowMap.SampleCmpLevelZero(
            g_shadowSampler, float3(uv + off, (float)cascade), dref);
    }
    return sum * 0.125f;
}

// The cascades at a view depth inside their range, blended over the last 10% of cascades 0..2.
// `valid` turns false when the point lies outside its cascade.
float SampleCascades(float viewZ, float3 pos, float3 n, float NdotLg, float ign, inout bool valid)
{
    int cascade = 3;
    float prevSplit = 0.0f;
    float nextSplit = CascadeSplits.w;
    if (viewZ < CascadeSplits.x)
    {
        cascade   = 0;
        nextSplit = CascadeSplits.x;
    }
    else if (viewZ < CascadeSplits.y)
    {
        cascade   = 1;
        prevSplit = CascadeSplits.x;
        nextSplit = CascadeSplits.y;
    }
    else if (viewZ < CascadeSplits.z)
    {
        cascade   = 2;
        prevSplit = CascadeSplits.y;
        nextSplit = CascadeSplits.z;
    }

    const float rotAngle   = ign * 6.2831853f;
    const float span       = max(nextSplit - prevSplit, 1e-4f);
    const float blendStart = nextSplit - span * 0.10f;
    const float blendT     = saturate((viewZ - blendStart) / (span * 0.10f));
    if (cascade == 3 || blendT <= 0.0f)
        return SampleCascadeVogelPCF(cascade, pos, n, NdotLg, rotAngle, valid);
    if (CascadeInfo.w > 0.5f)
    {
        // Under TAA/FSR, IGN-dithered cascade switch gives zero extra shadow taps.
        const int pick = (ign < blendT) ? (cascade + 1) : cascade;
        return SampleCascadeVogelPCF(pick, pos, n, NdotLg, rotAngle, valid);
    }
    bool nextValid = true;
    const float s0 = SampleCascadeVogelPCF(cascade,     pos, n, NdotLg, rotAngle, valid);
    const float s1 = SampleCascadeVogelPCF(cascade + 1, pos, n, NdotLg, rotAngle, nextValid);
    return lerp(s0, s1, blendT);
}

// The cached maps of the level's meshes; lit without them.
float SampleFarSunShadow(float3 pos, float3 n, float NdotLg, float ign)
{
    if (!FarSunShadowEnabled())
        return 1.0f;
    return FarSunShadowPCF(pos, n, NdotLg, ign);
}

// Sun visibility: the cascades, then the far maps past them and wherever a reflected view
// leaves them.
float SampleSunShadow(float viewZ, float3 pos, float3 n, float NdotLg, float ign)
{
    if (viewZ >= CascadeInfo.z)
        return SampleFarSunShadow(pos, n, NdotLg, ign);

    bool valid = true;
    const float shadow = SampleCascades(viewZ, pos, n, NdotLg, ign, valid);
    if (!valid && FarSunShadowEnabled())
        return FarSunShadowPCF(pos, n, NdotLg, ign);
    if (viewZ <= CascadeInfo.y)
        return shadow;
    // Smooth far fade over the last 12% of the shadow range.
    const float fade = smoothstep(CascadeInfo.y, CascadeInfo.z, viewZ);
    return lerp(shadow, SampleFarSunShadow(pos, n, NdotLg, ign), fade);
}

// Billboards: the shadow passes turn each card toward the light (ShadowDepth.hlsl), the lit pass
// toward the camera. The two cards cross on the card's vertical axis, so half of the camera-facing
// card lies behind its own caster and would shadow itself. Shadow lookups use the same (side, up)
// point of the card as the light sees it, normal-offset along that card's facing.
void BillboardShadowReceiver(float3 base, float2 offset, float3 toward, out float3 pos, out float3 n)
{
    const BillboardFrame frame = BillboardFacing(toward);
    pos = BillboardExpand(base, frame.right, offset);
    n   = frame.f;
}

// Selects D3D11 TextureCube face index (0=+X, 1=-X, 2=+Y, 3=-Y, 4=+Z, 5=-Z) for direction v.
int PointShadowFaceIndex(float3 v)
{
    float3 a = abs(v);
    if (a.x >= a.y && a.x >= a.z)
        return (v.x >= 0.0f) ? 0 : 1;
    if (a.y >= a.z)
        return (v.y >= 0.0f) ? 2 : 3;
    return (v.z >= 0.0f) ? 4 : 5;
}

// 6-tap IGN-rotated Vogel disk hardware PCF against the Reversed-Z local shadow atlas.
// Uses distance- and resolution-scaled normal-offset bias and clamps taps inside tile bounds.
float SampleLocalShadowVogelPCF(int tileIdx, float3 worldPos, float3 gN,
                                float3 toLightDir, float distToLight, float rotAngle)
{
    LocalShadowTile tile = g_localShadowTiles[tileIdx];
    float NdotL = saturate(dot(gN, toLightDir));
    float texelWorld = tile.BiasParams.x * distToLight;
    float3 samplePos = worldPos + gN * (texelWorld * (1.25f * (1.0f - NdotL) + 0.35f));

    float4 sc = mul(float4(samplePos, 1.0f), tile.ViewProj);
    if (sc.w <= 1e-5f)
        return 1.0f;
    float3 ndc = sc.xyz / sc.w;
    float2 tileUV = float2(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
    if (saturate(tileUV.x) != tileUV.x || saturate(tileUV.y) != tileUV.y || ndc.z <= 0.0f)
        return 1.0f;

    float2 atlasUV = tile.UvRect.xy + tileUV * tile.UvRect.zw;
    // Depth-proportional Reversed-Z bias: multiplying by (1 + k) scales the world-space
    // bias as O(distance) rather than O(distance^2 / near).
    float dref = saturate(ndc.z * (1.0f + tile.BiasParams.y));

    const float filterRadius = 1.5f * tile.BiasParams.z;
    const float goldenAngle  = 2.39996323f;
    float sum = 0.0f;
    [unroll] for (int i = 0; i < 6; ++i)
    {
        float r     = sqrt(((float)i + 0.5f) / 6.0f) * filterRadius;
        float theta = (float)i * goldenAngle + rotAngle;
        float2 uv   = clamp(atlasUV + float2(cos(theta), sin(theta)) * r,
                            tile.ClampedUv.xy, tile.ClampedUv.zw);
        sum += g_localShadowAtlas.SampleCmpLevelZero(g_localShadowSampler, uv, dref);
    }
    return sum / 6.0f;
}

int PointShadowTileForFace(PointLight pl, int face)
{
    if (face < 2) return (face == 0) ? pl.ShadowTiles0.x : pl.ShadowTiles0.y;
    if (face < 4) return (face == 2) ? pl.ShadowTiles0.z : pl.ShadowTiles0.w;
    return (face == 4) ? pl.ShadowTiles1.x : pl.ShadowTiles1.y;
}

float SamplePointShadowVogelPCF(PointLight pl, float3 worldPos, float3 gN,
                                float3 toLightDir, float distToLight, float rotAngle)
{
    int initFace = PointShadowFaceIndex(worldPos - pl.Position);
    int initTile = PointShadowTileForFace(pl, initFace);
    if (initTile < 0)
        return 1.0f;
    float texelWorld = g_localShadowTiles[initTile].BiasParams.x * distToLight;
    float NdotL      = saturate(dot(gN, toLightDir));
    float3 samplePos = worldPos + gN * (texelWorld * (1.25f * (1.0f - NdotL) + 0.35f));
    int face         = PointShadowFaceIndex(samplePos - pl.Position);
    int tileIdx      = PointShadowTileForFace(pl, face);
    if (tileIdx < 0)
        tileIdx = initTile;
    return SampleLocalShadowVogelPCF(tileIdx, worldPos, gN, toLightDir, distToLight, rotAngle);
}

// Blends this draw's projected decals (DecalMask, lowest index first) into the
// surface before lighting: albedo and roughness/metallic by coverage, the normal
// toward the decal's normal map in the decal's own tangent frame. gN is the
// geometric normal the angle fade compares with the decal's +Y. specGloss: F0
// comes from the material texture and blends toward the decal's here (the
// metal/roughness caller recomputes it from albedo and metallic). Returns true
// when any decal covered the pixel.
bool ApplyDecals(float3 worldPos, float3 gN, bool specGloss, inout float3 albedo, inout float3 N,
                 inout float roughness, inout float metallic, inout float3 F0)
{
    bool applied = false;
    // Gradients for SampleGrad: which decals cover a pixel varies across a quad.
    const float3 dPdx = ddx(worldPos);
    const float3 dPdy = ddy(worldPos);
    [loop] for (uint word = 0; word < 2; ++word)
    {
        uint bits = word == 0 ? DecalMask.x : DecalMask.y;
        [loop] while (bits != 0)
        {
            const uint index = word * 32 + firstbitlow(bits);
            bits &= bits - 1;
            const DecalData d = g_decals[index];
            const float3 p = mul(float4(worldPos, 1.0f), d.WorldToDecal).xyz;
            if (any(abs(p) > 0.5f))
                continue;
            // Receivers facing away from the projection fade out, and so does the
            // box's top and bottom eighth, so a thin box ends softly.
            const float fade = saturate(dot(gN, d.AxisY) * d.AngleFadeScale + d.AngleFadeBias)
                             * saturate((0.5f - abs(p.y)) * 8.0f);
            if (fade <= 0.0f)
                continue;
            const float3x3 toDecal = (float3x3)d.WorldToDecal;
            const float2 uv = float2(p.x + 0.5f, 0.5f - p.z);
            const float2 gx = mul(dPdx, toDecal).xz * float2(1.0f, -1.0f);
            const float2 gy = mul(dPdy, toDecal).xz * float2(1.0f, -1.0f);
            float4 color = float4(1.0f, 1.0f, 1.0f, 1.0f);
            if (d.AlbedoSlice >= 0)
                color = g_decalAlbedo.SampleGrad(g_decalSampler, float3(uv, d.AlbedoSlice), gx, gy);
            const float a = color.a * d.Opacity * fade;
            if (a <= 0.0f)
                continue;
            const float3 decalAlbedo = color.rgb * d.Color;
            if ((d.Flags & 1u) != 0u)
                albedo = lerp(albedo, decalAlbedo, a);
            if ((d.Flags & 2u) != 0u)
            {
                roughness = lerp(roughness, d.Roughness, a);
                metallic  = lerp(metallic, d.Metallic, a);
                if (specGloss)
                    F0 = lerp(F0, lerp(float3(0.04f, 0.04f, 0.04f), decalAlbedo, d.Metallic), a);
            }
            if (d.NormalSlice >= 0 && d.NormalStrength > 0.0f)
            {
                float2 rg = g_decalNormal.SampleGrad(g_decalSampler, float3(uv, d.NormalSlice), gx, gy).rg
                          * 2.0f - 1.0f;
                const float3 nt = float3(rg, sqrt(saturate(1.0f - dot(rg, rg))));
                // +u along AxisX, +v along -AxisZ, both laid onto the surface.
                float3 T = d.AxisX - N * dot(N, d.AxisX);
                float3 B = -d.AxisZ - N * dot(N, -d.AxisZ);
                if (dot(T, T) > 1e-6f && dot(B, B) > 1e-6f)
                {
                    T = normalize(T);
                    B = B - T * dot(T, B);
                    if (dot(B, B) > 1e-6f)
                    {
                        const float3 decalN = normalize(T * nt.x + normalize(B) * nt.y + N * nt.z);
                        N = normalize(lerp(N, decalN, a * d.NormalStrength));
                    }
                }
            }
            applied = true;
        }
    }
    return applied;
}

PSOut PS_Main(PSIn input, bool isFrontFace : SV_IsFrontFace)
{
    PSOut o;
    o.velocity = ComputeVelocity(input.CurrClip, input.PrevClip);
    if (ClipEnabled > 0.5f)
        clip(input.WorldPos.y - PlaneY - 0.01f);
    if (Unlit > 0.5f && Unlit < 1.5f)
    {
        o.color  = float4(AlbedoTint, 1.0f);
        o.normal = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return o;
    }

    // Normal map → world-space N; the detail normal is UDN-blended in tangent space.
#if FOX_TERRAIN
    float4 albedo;
    float3 tbn_n;
    SampleTerrain(input, albedo, tbn_n);
    // Terrain layer alpha is roughness data (or unused), never opacity.
    float terrainRoughness = TerrainParams.y > 0.5f ? albedo.a : 1.0f;
    albedo.a = 1.0f;
#else
    float3 tbn_n  = SampleTangentNormal(g_normal, SlotUV(SLOT_NORMAL, input));
#endif
    if (SlotFlags.z > 0.5f)
    {
        float3 detailN = SampleTangentNormal(g_detailNormal, SlotUV(SLOT_DETAIL_NORMAL, input));
        tbn_n = normalize(float3(tbn_n.xy + detailN.xy * SlotUVB.w, tbn_n.z));
    }
    float3x3 TBN  = float3x3(normalize(input.T), normalize(input.B), normalize(input.N));
#if !FOX_TERRAIN
    // World-planar normal maps (UV set 3) align T with +world X (+u) and B with +world Z (+v).
    if (SlotUVA.y > 2.5f)
    {
        float3 N0 = normalize(input.N);
        float3 rawT = float3(1.0f, 0.0f, 0.0f) - N0 * N0.x;
        float  lenSqT = dot(rawT, rawT);
        if (lenSqT >= 1e-4f)
        {
            float3 T = rawT * rsqrt(lenSqT);
            float3 rawB = float3(0.0f, 0.0f, 1.0f) - N0 * N0.z;
            rawB -= T * dot(T, rawB);
            float lenSqB = dot(rawB, rawB);
            if (lenSqB >= 1e-4f)
                TBN = float3x3(T, rawB * rsqrt(lenSqB), N0);
        }
    }
#endif
    // Flip normals on double-sided backfaces so Fresnel/IBL/lighting shade the inside properly.
    // Billboards already compute a camera-facing normal in the VS.
    float  faceSign = (isFrontFace || ExtraParams.x > 0.5f) ? 1.0f : -1.0f;
    float3 N        = normalize(mul(tbn_n, TBN)) * faceSign;
    // A zero T or B (bad importer tangents) makes N NaN and the pixel black.
    if (dot(input.T, input.T) < 1e-12f || dot(input.B, input.B) < 1e-12f ||
        !(dot(N, N) > 0.5f))
        N = normalize(input.N) * faceSign;

    float3 V        = normalize(CameraPos - input.WorldPos);
#if !FOX_TERRAIN
    float4 albedo   = g_albedo.Sample(g_sampler, SlotUV(SLOT_ALBEDO, input));
#endif
    float albedoSampleAlpha = albedo.a;
    // Vertex colour tint: 1 = multiply RGB, 2 = albedo-alpha mask (alpha is mask, not opacity),
    // 3 = multiply RGBA (ribbon/skidmark decals fading alpha per vertex).
    if (TintParams.x > 2.5f)
    {
        albedo *= input.Color;
    }
    else if (TintParams.x > 1.5f)
    {
        albedo.rgb *= lerp(float3(1.0f, 1.0f, 1.0f), input.Color.rgb, albedo.a);
        albedo.a = 1.0f;
    }
    else if (TintParams.x > 0.5f)
    {
        albedo.rgb *= input.Color.rgb;
    }
    // Detail albedo (sRGB rgb, linear alpha):
    // 0 = overlay (scaled by TintParams.w = 1 / neutral), 1 = multiply, 2 = alphaBlend.
    // Albedo alpha is never changed by detail.
    if (SlotFlags.y > 0.5f)
    {
        float4 detail = g_detailAlbedo.Sample(g_sampler, SlotUV(SLOT_DETAIL_ALBEDO, input));
        float  s      = TintParams.z;
        if (TintParams.y > 1.5f)
            albedo.rgb = lerp(albedo.rgb, detail.rgb, saturate(detail.a * s));
        else if (TintParams.y > 0.5f)
            albedo.rgb *= lerp(float3(1.0f, 1.0f, 1.0f), detail.rgb, s);
        else
            albedo.rgb *= lerp(float3(1.0f, 1.0f, 1.0f), detail.rgb * TintParams.w, s);
    }
    albedo.rgb     *= AlbedoTint;

    // Alpha test (cutout): discard fragments below threshold. A temporal resolve
    // (TAA/FSR) lets the threshold move per pixel and frame, trading the hard
    // edge for stable dithered coverage instead of crawling holes.
    if (AlphaCutoff > 0.0f)
    {
        float ign = InterleavedGradientNoise(input.Position.xy + FrameIndex * 5.588238f);
        clip(albedo.a - (AlphaCutoff + (ign - 0.5f) * CutoutDitherWidth));
    }
    if (Clearcoat.x > 0.0f && Clearcoat.z > 0.5f)
        albedo.a = 1.0f;

    // Viewport overrides preserve alpha testing and never modify materials.
    // 2 = textured unlit, 3 = flat wireframe (rasterizer supplies triangle edges).
    if (Unlit > 1.5f)
    {
        float3 emission = g_emissive.Sample(g_sampler, SlotUV(SLOT_EMISSIVE, input)).rgb
                        * EmissiveColor * EmissiveIntensity;
        o.color = float4(Unlit > 2.5f ? float3(0.65f, 0.75f, 0.85f) : albedo.rgb + emission, albedo.a);
        o.normal = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return o;
    }

    float roughness;
    float metallic;
    float3 F0;
#if FOX_TERRAIN
    roughness = max(saturate(terrainRoughness * RoughnessScale), 0.04f);
    metallic  = 0.0f;
    F0        = float3(0.04f, 0.04f, 0.04f);
#else
    // See MaterialCB Workflow comment for the t1 texture interpretations.
    float2 roughnessUV = SlotUV(SLOT_ROUGHNESS, input);
    float4 mrSample = g_roughness.Sample(g_sampler, roughnessUV);
    if (Workflow > 1.5f) // spec/gloss: RGB drives F0 directly, no metal term
    {
        float gloss = saturate(mrSample.a * GlossinessFactor);
        roughness = max(saturate((1.0f - gloss) * RoughnessScale), 0.04f);
        metallic  = 0.0f;
        F0        = mrSample.rgb;
    }
    else
    {
        float roughSample = Workflow > 0.5f ? mrSample.g : mrSample.r;
        roughness = max(saturate(roughSample * RoughnessScale), 0.04f);
        float metalSample = Workflow > 0.5f ? mrSample.b
                                            : g_metallic.Sample(g_sampler, roughnessUV).r;
        metallic  = saturate(metalSample * Metallic);
        F0        = lerp(float3(0.04f, 0.04f, 0.04f), albedo.rgb, metallic);
    }
#endif
    if (ExtraParams.w > 0.5f)
    {
        SampleWater(input.WorldPos, N, roughness);
        // A wave facing away from the eye would mirror what is below the horizon.
        N = normalize(N + V * max(0.02f - dot(N, V), 0.0f));
        F0 = float3(0.02f, 0.02f, 0.02f);
    }
    // Projected decals: before the specular AA kernel, which then sees their normals.
    if ((DecalMask.x | DecalMask.y) != 0u)
    {
#if FOX_TERRAIN
        const bool specGloss = false;
#else
        const bool specGloss = Workflow > 1.5f;
#endif
        if (ApplyDecals(input.WorldPos, normalize(input.N) * faceSign, specGloss,
                        albedo.rgb, N, roughness, metallic, F0) && !specGloss)
            F0 = lerp(float3(0.04f, 0.04f, 0.04f), albedo.rgb, metallic);
        roughness = max(roughness, 0.04f);
    }

    // Geometric specular AA: widen roughness where the shaded normal changes
    // faster than a pixel, so sub-pixel highlights stop shimmering (thin bars,
    // high-curvature edges). Kaplanyan-style normal-variance kernel.
    {
        float3 dndx = ddx(N);
        float3 dndy = ddy(N);
        float  variance = dot(dndx, dndx) + dot(dndy, dndy);
        float  kernelRoughness = min(2.0f * variance, 0.18f);
        roughness = sqrt(saturate(roughness * roughness + kernelRoughness));
    }

    // Clearcoat (KHR_materials_clearcoat): dielectric coat over the base PBR lobe using the
    // interpolated vertex normal. Branching on Clearcoat.x > 0 is uniform across the draw call.
    float3 Nv        = normalize(input.N) * faceSign;
    float  coat      = 0.0f;
    float  coatRough = 0.04f;
    float  baseAtten = 1.0f;
    if (Clearcoat.x > 0.0f)
    {
        uint  coatTexMask = (uint)(Clearcoat.w + 0.5f);
        float coatTex = 1.0f;
        if ((coatTexMask & 1u) != 0u)
        {
            float2 uv = SetUV(ClearcoatUV.x, input) * ClearcoatST[0].xy + ClearcoatST[0].zw;
            coatTex = g_clearcoat.Sample(g_sampler, uv).r;
        }
        float coatRoughTex = 1.0f;
        if ((coatTexMask & 2u) != 0u)
        {
            float2 uv = SetUV(ClearcoatUV.y, input) * ClearcoatST[1].xy + ClearcoatST[1].zw;
            coatRoughTex = g_clearcoatRoughness.Sample(g_sampler, uv).g;
        }
        coat      = saturate(Clearcoat.x * coatTex * (Clearcoat.z > 0.5f ? albedoSampleAlpha : 1.0f));
        coatRough = max(saturate(Clearcoat.y * coatRoughTex), 0.04f);

        float3 dnvdx = ddx(Nv);
        float3 dnvdy = ddy(Nv);
        float  coatVariance = dot(dnvdx, dnvdx) + dot(dnvdy, dnvdy);
        float  coatKernelRoughness = min(2.0f * coatVariance, 0.18f);
        coatRough = sqrt(saturate(coatRough * coatRough + coatKernelRoughness));

        float NdotVc = max(dot(Nv, V), 0.0f);
        float Fc     = F_Schlick(NdotVc, float3(0.04f, 0.04f, 0.04f)).x;
        baseAtten    = 1.0f - coat * Fc;
    }

    float3 L    = normalize(LightDir);
    float  NdotL = max(dot(N, L), 0.0f);

    // Stabilized 4-cascade directional shadow with 10% transition blend, far fade,
    // IGN-rotated Vogel disk PCF, and back-face / zero-sun early-out.
    float shadow = 1.0f;
    float3 gN    = normalize(input.N) * faceSign;
    float NdotLg = dot(gN, L);
    // Billboard card base point: the lit pass expanded it along input.T (the camera-facing right).
    const bool   isBillboard   = ExtraParams.x > 0.5f;
    const float3 billboardBase = input.WorldPos - input.T * input.TexCoord2.x
                               - float3(0.0f, input.TexCoord2.y, 0.0f);
    float3 sunShadowPos = input.WorldPos;
    float3 sunShadowN   = gN;
    if (isBillboard)
    {
        BillboardShadowReceiver(billboardBase, input.TexCoord2, L, sunShadowPos, sunShadowN);
        NdotLg = dot(sunShadowN, L);
    }
    if (ReceiveShadows > 0.5f && DebugLightMode <= 0.5f)
    {
        if (NdotLg <= 0.0f && ExtraParams.x <= 0.5f)
        {
            // Geometric back-faces are self-shadowed (prevents normal-map light leaks).
            shadow = 0.0f;
        }
        else if (DebugShadow > 0.5f || dot(LightColor, LightColor) > 0.0f)
        {
            // Temporal IGN seed when TAA/FSR is active; static screen-space IGN otherwise.
            const float temporalOffset = (CascadeInfo.w > 0.5f) ? (FrameIndex * 5.588238f) : 0.0f;
            const float ign = InterleavedGradientNoise(input.Position.xy + temporalOffset);
            shadow = SampleSunShadow(input.ViewZ, sunShadowPos, sunShadowN, saturate(NdotLg), ign);
        }
    }
    if (DebugLightMode > 0.5f) shadow = 1.0f;

    // IBL ambient, darkened by baked occlusion (never the direct light terms; GTAO
    // multiplies the image afterwards, weighted down where the sun lights the pixel,
    // so the two combine by product).
    float ao = 1.0f;
    if (SlotFlags.x > 0.5f)
    {
        float2 occlusion = g_occlusion.Sample(g_sampler, SlotUV(SLOT_OCCLUSION, input)).rg;
        ao = lerp(1.0f, SlotFlags.w > 0.5f ? occlusion.g : occlusion.r, OcclusionStrength);
    }
    float3 ibl = IBL(N, V, input.WorldPos, albedo.rgb, roughness, metallic, F0);
    if (Clearcoat.x > 0.0f)
        ibl = ibl * baseAtten + coat * ClearcoatIBL(Nv, V, input.WorldPos, coatRough);
    float3 color = ibl * ao;

    // Directional light (Cook-Torrance) — tracked separately so ContactShadows
    // only attenuates the direct sun share instead of darkening IBL/emissive/local lights.
    float3 sunBase = CookTorrance(N, V, L, albedo.rgb, roughness, metallic, F0);
    float3 sunTerm = LightColor * (Clearcoat.x > 0.0f
        ? (sunBase * baseAtten + coat * ClearcoatSpecular(Nv, V, L, coatRough))
        : sunBase);
    // Billboard foliage: wrapped (half-Lambert) diffuse stands in for sunlight
    // passing through the leaves, so cards facing away from the sun are not
    // black. Equal to Lambert when the card faces the sun; never below it.
    if (ExtraParams.x > 0.5f)
    {
        float wrap = saturate(dot(N, L) * 0.5f + 0.5f);
        sunTerm += LightColor * albedo.rgb * (1.0f - metallic) / PI * (wrap - NdotL);
    }
    float3 sunDirect = shadow * sunTerm;
    color += sunDirect;

    float localRotAngle = InterleavedGradientNoise(
        input.Position.xy + ((CascadeInfo.w > 0.5f) ? (FrameIndex * 5.588238f) : 0.0f)) * 6.2831853f;

    // Point lights (unified Reversed-Z local shadow atlas, up to all 8 lights)
    for (int i = 0; i < NumPointLights; ++i)
    {
        float3 toL = PointLights[i].Position - input.WorldPos;
        float  d   = length(toL);
        if (d >= PointLights[i].Radius || d <= 1e-5f) continue;
        float  atten = 1.0f - (d / PointLights[i].Radius);
        atten        = atten * atten;

        float3 PL = toL / d;
        float ptShadow = 1.0f;
        if (ReceiveShadows > 0.5f)
        {
            if (dot(gN, PL) <= 0.0f && ExtraParams.x <= 0.5f)
            {
                ptShadow = (PointLights[i].ShadowTiles0.x >= 0 || PointLights[i].ShadowTiles0.y >= 0 ||
                            PointLights[i].ShadowTiles0.z >= 0 || PointLights[i].ShadowTiles0.w >= 0 ||
                            PointLights[i].ShadowTiles1.x >= 0 || PointLights[i].ShadowTiles1.y >= 0) ? 0.0f : 1.0f;
            }
            else if (isBillboard)
            {
                float3 pos, n;
                BillboardShadowReceiver(billboardBase, input.TexCoord2,
                                        PointLights[i].Position - billboardBase, pos, n);
                const float3 toS = PointLights[i].Position - pos;
                const float  dS  = max(length(toS), 1e-5f);
                ptShadow = SamplePointShadowVogelPCF(PointLights[i], pos, n, toS / dS, dS, localRotAngle);
            }
            else
            {
                ptShadow = SamplePointShadowVogelPCF(
                    PointLights[i], input.WorldPos, gN, PL, d, localRotAngle);
            }
        }

        float3 ptBase = CookTorrance(N, V, PL, albedo.rgb, roughness, metallic, F0);
        if (Clearcoat.x > 0.0f)
            color += ptShadow * atten * PointLights[i].Color
                   * (ptBase * baseAtten + coat * ClearcoatSpecular(Nv, V, PL, coatRough));
        else
            color += ptShadow * atten * PointLights[i].Color * ptBase;
    }

    // Spot lights (unified Reversed-Z local shadow atlas)
    [loop]
    for (int si = 0; si < NumSpotLights; ++si)
    {
        SpotLightEntry sl = SpotLights[si];
        float3 toSpot = sl.Position - input.WorldPos;
        float  dist   = length(toSpot);

        if (dist < sl.Range && dist > 1e-5f)
        {
            float3 SL    = toSpot / dist;
            float  cosA  = dot(-SL, normalize(sl.Direction));
            float  cone  = smoothstep(sl.OuterCos, sl.InnerCos, cosA);

            if (cone > 0.0f)
            {
                float distAtten = 1.0f - (dist / sl.Range);
                distAtten       = distAtten * distAtten;

                float spotShadow = 1.0f;
                if (ReceiveShadows > 0.5f && sl.ShadowTile >= 0)
                {
                    if (dot(gN, SL) <= 0.0f && ExtraParams.x <= 0.5f)
                        spotShadow = 0.0f;
                    else if (isBillboard)
                    {
                        float3 pos, n;
                        BillboardShadowReceiver(billboardBase, input.TexCoord2,
                                                sl.Position - billboardBase, pos, n);
                        const float3 toS = sl.Position - pos;
                        const float  dS  = max(length(toS), 1e-5f);
                        spotShadow = SampleLocalShadowVogelPCF(
                            sl.ShadowTile, pos, n, toS / dS, dS, localRotAngle);
                    }
                    else
                        spotShadow = SampleLocalShadowVogelPCF(
                            sl.ShadowTile, input.WorldPos, gN, SL, dist, localRotAngle);
                }

                float3 spotBase = CookTorrance(N, V, SL, albedo.rgb, roughness, metallic, F0);
                if (Clearcoat.x > 0.0f)
                    color += spotShadow * cone * distAtten * sl.Color
                           * (spotBase * baseAtten + coat * ClearcoatSpecular(Nv, V, SL, coatRough));
                else
                    color += spotShadow * cone * distAtten * sl.Color * spotBase;
            }
        }
    }

    if (DebugShadow > 0.5f)
    {
        o.color  = float4(shadow, shadow, shadow, 1.0f);
        o.normal = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return o;
    }
    if (DebugLightMode > 2.5f)
    {
        o.color  = float4(roughness.xxx, 1.0f);
        o.normal = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return o;
    }
    if (DebugLightMode > 1.5f)
    {
        o.color  = float4(NdotL, NdotL, NdotL, 1.0f);
        o.normal = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return o;
    }

    // Emissive contribution (added directly to HDR color, feeds into bloom). Above the
    // self-lit reference exposure only (P / ref)^weight of the extra exposure reaches
    // it (ToneMap::SelfLitScale), so lamps do not bloom over a dark frame.
    float3 emissive = g_emissive.Sample(g_sampler, SlotUV(SLOT_EMISSIVE, input)).rgb;
    float emissiveSum = emissive.r + emissive.g + emissive.b;
    if (emissiveSum > 0.001f)
    {
        float overRef = PreExposure / max(SelfLitRefExposure, 1e-8f);
        float selfLit = overRef > 1.0f ? pow(overRef, saturate(ExtraParams.y) - 1.0f) : 1.0f;
        color += emissive * EmissiveColor * (EmissiveIntensity * selfLit);
    }

    // Store view-space normal (xyz) for GTAO/ContactShadows and direct-sun luminance
    // fraction (w) so ContactShadows only attenuates direct sun light and GTAO keeps
    // less of its occlusion where the sun lights the pixel.
    float3 viewN = normalize(mul(N, (float3x3)View));
    static const float3 LUMA = float3(0.2126f, 0.7152f, 0.0722f);
    float sunFrac = saturate(dot(sunDirect, LUMA) / max(dot(color, LUMA), 1e-4f));

    o.color  = float4(color * PreExposure, albedo.a);
    o.normal = float4(viewN * 0.5f + 0.5f, sunFrac);
    return o;
}
