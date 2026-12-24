// Basic.hlsl — forward PBR + equirectangular IBL + directional/point shadows.
// Registers: b0=ViewCB, b1=LightCB, b2=PointLightCB, b4=ForwardShadowCB, b5=SpotLightCB, b6=CSMCB,
//            b7=PlanarReflectionCB, b9=ReflectionProbeCB
//            t3=shadowMap, t4=irradiance, t5-t6=local shadows, t8=probe irradiance, t10=prefiltered environment,
//            t11=BRDF LUT, t12=planar reflection, t13=ambient visibility, t14=contact shadow (FOX_PREPASSED), t28=reflection probe array, t29=instances, t30=projected decals,
//            t31=decal albedo array, t32=decal normal array, t33=materials; set 1=every material texture
//            s0=sampler, s1=shadowSampler(cmp), s2=local shadow sampler(cmp), s3=decal sampler (clamp),
//            s4=equirect sampler (U wrap, V clamp), s5=clamp sampler (BRDF LUT, planar reflection)
// FOX_TERRAIN=1 (layered terrain permutation) replaces albedo, roughness and normal sampling.
// VS reads b1 (CameraPos) and the material (ExtraParams) for cylindrical billboards.

#ifndef FOX_TERRAIN
#define FOX_TERRAIN 0
#endif

// FOX_PREPASS=1: writes only the normal, roughness and velocity of opaque surfaces, and depth.
// FOX_PREPASSED=1: shades what the prepass left visible and reads the screen-space occlusion made from it.
#ifndef FOX_PREPASS
#define FOX_PREPASS 0
#endif
#ifndef FOX_PREPASSED
#define FOX_PREPASSED 0
#endif

#include "Billboard.hlsli"

cbuffer ViewCB : register(b0)
{
    row_major matrix View;
    row_major matrix Projection;
    row_major matrix ViewProjNoJitter;  // current frame, no TAA jitter
    row_major matrix PrevViewProj;      // last frame, no TAA jitter
};

// One drawn object (ForwardPipeline::InstanceData); a draw starts at its first instance.
struct InstanceData
{
    row_major matrix Model;
    row_major matrix PrevModel;         // last frame's model matrix
    uint2 DecalMask;                    // g_decals to shade: bit i of x = decal i, of y = decal 32 + i
    uint  MaterialIndex;
    uint  _instancePad;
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

struct MaterialData
{
    float3 AlbedoTint;  float  RoughnessScale;
    float  Metallic;    float  Unlit;  float  DebugShadow;  float  AlphaCutoff;
    float  EmissiveIntensity;  float3 EmissiveColor;
    // Workflow: 0 = separate maps (TEX_ROUGHNESS.r, TEX_METALLIC.r),
    //            1 = packed MR (TEX_ROUGHNESS = x, roughness, metallic),
    //            2 = spec/gloss (TEX_ROUGHNESS.rgb specular color, .a glossiness)
    float  Workflow;    float  GlossinessFactor;  float ReceiveShadows; float OcclusionStrength;
    // Per-slot UV set and tiling, slots: 0 albedo, 1 normal, 2 roughness (and metallic),
    // 3 emissive, 4 occlusion, 5 detail albedo, 6 detail normal.
    float4 SlotST[7];   // xy scale, zw offset: uv * scale + offset
    float4 SlotUVA;     // UV set (0..2 = TEXCOORD0..2, 3 = world X/Z) of slots 0-3
    float4 SlotUVB;     // UV set of slots 4-6, w = DetailNormalStrength
    float4 SlotFlags;   // x hasOcclusion, y hasDetailAlbedo, z hasDetailNormal, w occlusionChannel (0 R, 1 G)
    float4 TintParams;  // x = vertex tint mode (0 none, 1 multiply, 2 albedoAlphaMask), y = detail albedo mode (0 overlay, 1 multiply, 2 alphaBlend), z = detail albedo strength, w = overlay neutral scale (1 / neutral)
    float4 TerrainScale;   // world X/Z scale of terrain layers A-D
    float4 TerrainParams;  // x layerCount, y albedoAlphaIsRoughness, z overlayStrength, w overlay uvSet
    float4 TerrainParams2; // x splat uvSet
    float4 TerrainST;      // xy splat uv scale, zw overlay uv scale
    float4 Clearcoat;      // x factor, y roughness, z maskFromAlbedoAlpha, w hasTextures bitmask (1 coat, 2 rough)
    float4 ClearcoatST[2]; // 0 coat, 1 coat roughness: xy scale, zw offset
    float4 ClearcoatUV;    // x coat uv set, y coat-roughness uv set
    float4 ExtraParams; // x = 1 cylindrical billboard (VS: TexCoord2 is the card offset), y emissive exposure weight, zw unused
    uint   Textures[20];   // indices into g_textures, see TEX_*; 0 = none, reads zero
};
StructuredBuffer<MaterialData> g_materials : register(t33);
// Every material texture (Device::TextureIndex). Slang ignores the set unless both annotations name it.
[[vk::binding(0, 1)]] Texture2D g_textures[] : register(t0, space1);

static uint  g_materialIndex; // set first thing by both entry points
static uint2 g_decalMask;
#define Mat g_materials[g_materialIndex]
#define MAT_TEXTURE(slot) g_textures[Mat.Textures[slot]]

// ForwardPipeline k_materialTextures order.
static const uint TEX_ALBEDO = 0;
static const uint TEX_ROUGHNESS = 1; // see Workflow
static const uint TEX_NORMAL = 2;
static const uint TEX_METALLIC = 3;
static const uint TEX_EMISSIVE = 4;
static const uint TEX_OCCLUSION = 5;
static const uint TEX_DETAIL_ALBEDO = 6;
static const uint TEX_DETAIL_NORMAL = 7;
static const uint TEX_TERRAIN_ALBEDO = 8; // layers A-D; alpha = roughness when TerrainParams.y
static const uint TEX_SPLAT = 12;
static const uint TEX_OVERLAY = 13;
static const uint TEX_TERRAIN_NORMAL = 14; // layers A-D
static const uint TEX_CLEARCOAT = 18;
static const uint TEX_CLEARCOAT_ROUGHNESS = 19;

// Per-frame forward parameters.
cbuffer ForwardShadowCB : register(b4)
{
    float FrameIndex;         // dither animation step for cutout coverage
    float CutoutDitherWidth;  // 0 disables the dithered cutout threshold
    float PreExposure;        // lit output = radiance * PreExposure (ToneMap pre-exposure)
    float EnvDecode;          // 1 / storage scale of the global IBL maps (t4, t10)
    float SelfLitRefExposure; // emissive exposure weighting starts above this exposure
    float3 _forwardShadowPad;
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

// Unified Reversed-Z local shadow atlas tile metadata (LocalShadowAtlas::TileGPU).
struct LocalShadowTile
{
    row_major matrix ViewProj;
    float4 UvRect;     // xy = offset, zw = scale in [0, 1] atlas
    float4 ClampedUv;  // xy = min UV, zw = max UV (inset for PCF)
    float4 BiasParams; // x = normalBiasPerDist, y = depthBias, z = invAtlasRes, w = tileRes
};

Texture2DArray                 g_shadowMap          : register(t3);  // CSM cascade array
Texture2D                      g_irradiance         : register(t4);
Texture2D                      g_localShadowAtlas   : register(t5);  // Unified Reversed-Z local shadow atlas
StructuredBuffer<LocalShadowTile> g_localShadowTiles : register(t6); // Local shadow tile metadata
Texture2DArray                 g_probeIrradiance    : register(t8);  // local diffuse irradiance per probe
Texture2D                      g_prefilteredEnv     : register(t10);
Texture2D                      g_brdfLut            : register(t11);
Texture2D                      g_planarReflection   : register(t12);
#if FOX_PREPASSED
Texture2D<float>               g_ambientVisibility  : register(t13); // GTAO or SSAO: ambient light only
Texture2D<float>               g_contactShadow      : register(t14); // sunlight only
#endif
Texture2DArray                 g_reflectionProbes   : register(t28);
SamplerState                   g_sampler            : register(s0);
SamplerComparisonState         g_shadowSampler      : register(s1);  // CSM LESS_EQUAL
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
StructuredBuffer<DecalData>    g_decals             : register(t30);
Texture2DArray                 g_decalAlbedo        : register(t31);
Texture2DArray                 g_decalNormal        : register(t32);
SamplerState                   g_decalSampler       : register(s3);
SamplerState                   g_envSampler         : register(s4);  // equirect maps: U wraps, V clamps
SamplerState                   g_clampSampler       : register(s5);  // BRDF LUT, planar reflection

#include "Equirect.hlsli"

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
    uint   Instance  : SV_VulkanInstanceID; // counts from the draw's first instance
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
    nointerpolation uint  MaterialIndex : TEXCOORD10;
    nointerpolation uint2 DecalMask     : TEXCOORD11;
};

PSIn VS_Main(VSIn input)
{
    PSIn o;
    const InstanceData instance = g_instances[input.Instance];
    const float4x4 model = instance.Model, prevModel = instance.PrevModel;
    g_materialIndex  = instance.MaterialIndex;
    o.MaterialIndex  = instance.MaterialIndex;
    o.DecalMask      = instance.DecalMask;
    float4 world     = mul(float4(input.Position, 1.0f), model);
    float4 prevWorld = mul(float4(input.Position, 1.0f), prevModel);
    float3x3 m3      = (float3x3)model;
    if (Mat.ExtraParams.x > 0.5f)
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
        o.N = normalize(mul(input.Normal,    m3));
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

// Environment specular for reflection direction R at worldPos: probes whose box contains
// the pixel are sampled with a box-projected (parallax-corrected) direction and weighted by
// saturate(distance inside the box / blendDistance); weights above 1 are normalised and
// the remainder (1 - sum) comes from the global prefiltered map.
float3 SampleSpecularEnv(float3 R, float3 worldPos, float roughness)
{
    float envW, envH, envMips;
    g_prefilteredEnv.GetDimensions(0, envW, envH, envMips);
    float3 envColor = g_prefilteredEnv.SampleLevel(
        g_envSampler, DirectionToEquirect(R), roughness * (envMips - 1.0f)).rgb * EnvDecode;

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
                g_envSampler, float3(DirectionToEquirect(dir), (float)p), probeLod).rgb;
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
            g_clampSampler, reflectedUV, roughness * (planarMips - 1.0f)).rgb / max(PreExposure, 1e-8f);
        envColor = lerp(envColor, planar, confidence);
    }
    return envColor;
}

// Global irradiance blended with probe irradiance slices, weighted like the specular probes.
float3 SampleDiffuseEnv(float3 N, float3 worldPos)
{
    float2 uv = DirectionToEquirect(N);
    float3 irradiance = g_irradiance.SampleLevel(g_envSampler, uv, 0).rgb * EnvDecode;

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
                g_envSampler, float3(uv, (float)p), 0).rgb;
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
        g_clampSampler, float2(NdotV, 1.0f - roughness), 0).rg;

    float3 specular = envColor * (F0 * brdf.x + brdf.y) * IBLIntensity;

    return diffuse + specular;
}

float3 ClearcoatIBL(float3 Nv, float3 V, float3 worldPos, float coatRough)
{
    float  NdotV    = max(dot(Nv, V), 0.0f);
    float3 R        = reflect(-V, Nv);
    float3 envColor = SampleSpecularEnv(R, worldPos, coatRough);
    float2 brdf     = g_brdfLut.SampleLevel(
        g_clampSampler, float2(NdotV, 1.0f - coatRough), 0).rg;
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

// MaterialData slot indices (SlotST / SlotUVA / SlotUVB order).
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
    float set = (slot < 4 ? Mat.SlotUVA : Mat.SlotUVB)[slot & 3];
    return SetUV(set, i) * Mat.SlotST[slot].xy + Mat.SlotST[slot].zw;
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

#if FOX_TERRAIN
// Layered terrain: layer i tiles world X/Z * TerrainScale[i]; the result starts at
// layer A and lerps toward B, C, D by the splat's R, G, B. Tangent-space layer normals
// blend with the same weights and are UDN-applied onto the vertex TBN. The overlay
// multiplies the colour: w = strength * overlay.a, rgb *= 1 - w + w * overlay.rgb.
void SampleTerrain(PSIn i, out float4 albedo, out float3 normalTS)
{
    float2 xz = i.WorldPos.xz;
    float2 uv = xz * Mat.TerrainScale.x;
    albedo    = MAT_TEXTURE(TEX_TERRAIN_ALBEDO).Sample(g_sampler, uv);
    float3 n  = SampleTangentNormal(MAT_TEXTURE(TEX_TERRAIN_NORMAL), uv);
    if (Mat.TerrainParams.x > 1.5f)
    {
        float3 splat = MAT_TEXTURE(TEX_SPLAT).Sample(g_sampler, SetUV(Mat.TerrainParams2.x, i) * Mat.TerrainST.xy).rgb;
        uv     = xz * Mat.TerrainScale.y;
        albedo = lerp(albedo, MAT_TEXTURE(TEX_TERRAIN_ALBEDO + 1).Sample(g_sampler, uv), splat.r);
        n      = lerp(n, SampleTangentNormal(MAT_TEXTURE(TEX_TERRAIN_NORMAL + 1), uv), splat.r);
        if (Mat.TerrainParams.x > 2.5f)
        {
            uv     = xz * Mat.TerrainScale.z;
            albedo = lerp(albedo, MAT_TEXTURE(TEX_TERRAIN_ALBEDO + 2).Sample(g_sampler, uv), splat.g);
            n      = lerp(n, SampleTangentNormal(MAT_TEXTURE(TEX_TERRAIN_NORMAL + 2), uv), splat.g);
        }
        if (Mat.TerrainParams.x > 3.5f)
        {
            uv     = xz * Mat.TerrainScale.w;
            albedo = lerp(albedo, MAT_TEXTURE(TEX_TERRAIN_ALBEDO + 3).Sample(g_sampler, uv), splat.b);
            n      = lerp(n, SampleTangentNormal(MAT_TEXTURE(TEX_TERRAIN_NORMAL + 3), uv), splat.b);
        }
    }
    if (Mat.TerrainParams.z > 0.0f)
    {
        float4 overlay = MAT_TEXTURE(TEX_OVERLAY).Sample(g_sampler, SetUV(Mat.TerrainParams.w, i) * Mat.TerrainST.zw);
        float  w       = Mat.TerrainParams.z * overlay.a;
        albedo.rgb    *= 1.0f - w + w * overlay.rgb;
    }
    normalTS = normalize(n);
}
#endif

// 8-tap temporal IGN-rotated Vogel disk PCF for one directional shadow cascade.
// Uses isotropic normal-offset + Z-normalized bias (replaces fixed NDC bias and 3x3 grid).
float SampleCascadeVogelPCF(int cascade, float3 worldPos, float3 gN, float NdotLg, float rotAngle)
{
    float normalOffset = CascadeTexel[cascade] * (1.25f * (1.0f - NdotLg) + 0.35f);
    float3 samplePos   = worldPos + gN * normalOffset;

    float4 sc   = mul(float4(samplePos, 1.0f), CascadeVP[cascade]);
    float3 ndc  = sc.xyz / sc.w;
    float2 uv   = float2(ndc.x * 0.5f + 0.5f, -ndc.y * 0.5f + 0.5f);
    float  zBias = (CascadeTexel[cascade] * 0.5f) * CascadeDepthScale[cascade];
    float  dref = ndc.z - zBias;

    if (saturate(uv.x) != uv.x || saturate(uv.y) != uv.y || dref >= 1.0f)
        return 1.0f;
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

// Selects the cube map face index (0=+X, 1=-X, 2=+Y, 3=-Y, 4=+Z, 5=-Z) for direction v.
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
        uint bits = word == 0 ? g_decalMask.x : g_decalMask.y;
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

#if FOX_PREPASSED
// Clamped, because a 1x1 white texture stands in for an effect that is off.
float LoadVisibility(Texture2D<float> map, float2 position)
{
    uint width, height;
    map.GetDimensions(width, height);
    return map.Load(int3(min(uint2(position), uint2(width, height) - 1), 0));
}
#endif

PSOut PS_Main(PSIn input, bool isFrontFace : SV_IsFrontFace)
{
    g_materialIndex = input.MaterialIndex;
    g_decalMask     = input.DecalMask;
    PSOut o;
    o.velocity = ComputeVelocity(input.CurrClip, input.PrevClip);
    if (ClipEnabled > 0.5f)
        clip(input.WorldPos.y - PlaneY - 0.01f);
    if (Mat.Unlit > 0.5f && Mat.Unlit < 1.5f)
    {
        o.color  = float4(Mat.AlbedoTint, 1.0f);
        o.normal = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return o;
    }

    // Normal map → world-space N; the detail normal is UDN-blended in tangent space.
#if FOX_TERRAIN
    float4 albedo;
    float3 tbn_n;
    SampleTerrain(input, albedo, tbn_n);
    // Terrain layer alpha is roughness data (or unused), never opacity.
    float terrainRoughness = Mat.TerrainParams.y > 0.5f ? albedo.a : 1.0f;
    albedo.a = 1.0f;
#else
    float3 tbn_n  = SampleTangentNormal(MAT_TEXTURE(TEX_NORMAL), SlotUV(SLOT_NORMAL, input));
#endif
    if (Mat.SlotFlags.z > 0.5f)
    {
        float3 detailN = SampleTangentNormal(MAT_TEXTURE(TEX_DETAIL_NORMAL), SlotUV(SLOT_DETAIL_NORMAL, input));
        tbn_n = normalize(float3(tbn_n.xy + detailN.xy * Mat.SlotUVB.w, tbn_n.z));
    }
    float3x3 TBN  = float3x3(normalize(input.T), normalize(input.B), normalize(input.N));
#if !FOX_TERRAIN
    // World-planar normal maps (UV set 3) align T with +world X (+u) and B with +world Z (+v).
    if (Mat.SlotUVA.y > 2.5f)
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
    float  faceSign = (isFrontFace || Mat.ExtraParams.x > 0.5f) ? 1.0f : -1.0f;
    float3 N        = normalize(mul(tbn_n, TBN)) * faceSign;
    // A zero T or B (bad importer tangents) makes N NaN and the pixel black.
    if (dot(input.T, input.T) < 1e-12f || dot(input.B, input.B) < 1e-12f ||
        !(dot(N, N) > 0.5f))
        N = normalize(input.N) * faceSign;

    float3 V        = normalize(CameraPos - input.WorldPos);
#if !FOX_TERRAIN
    float4 albedo   = MAT_TEXTURE(TEX_ALBEDO).Sample(g_sampler, SlotUV(SLOT_ALBEDO, input));
#endif
    float albedoSampleAlpha = albedo.a;
    // Vertex colour tint: 1 = multiply RGB, 2 = albedo-alpha mask (alpha is mask, not opacity),
    // 3 = multiply RGBA (ribbon/skidmark decals fading alpha per vertex).
    if (Mat.TintParams.x > 2.5f)
    {
        albedo *= input.Color;
    }
    else if (Mat.TintParams.x > 1.5f)
    {
        albedo.rgb *= lerp(float3(1.0f, 1.0f, 1.0f), input.Color.rgb, albedo.a);
        albedo.a = 1.0f;
    }
    else if (Mat.TintParams.x > 0.5f)
    {
        albedo.rgb *= input.Color.rgb;
    }
    // Detail albedo (sRGB rgb, linear alpha):
    // 0 = overlay (scaled by TintParams.w = 1 / neutral), 1 = multiply, 2 = alphaBlend.
    // Albedo alpha is never changed by detail.
    if (Mat.SlotFlags.y > 0.5f)
    {
        float4 detail = MAT_TEXTURE(TEX_DETAIL_ALBEDO).Sample(g_sampler, SlotUV(SLOT_DETAIL_ALBEDO, input));
        float  s      = Mat.TintParams.z;
        if (Mat.TintParams.y > 1.5f)
            albedo.rgb = lerp(albedo.rgb, detail.rgb, saturate(detail.a * s));
        else if (Mat.TintParams.y > 0.5f)
            albedo.rgb *= lerp(float3(1.0f, 1.0f, 1.0f), detail.rgb, s);
        else
            albedo.rgb *= lerp(float3(1.0f, 1.0f, 1.0f), detail.rgb * Mat.TintParams.w, s);
    }
    albedo.rgb     *= Mat.AlbedoTint;

    // Alpha test (cutout): discard fragments below threshold. A temporal resolve
    // (TAA/FSR) lets the threshold move per pixel and frame, trading the hard
    // edge for stable dithered coverage instead of crawling holes.
    if (Mat.AlphaCutoff > 0.0f)
    {
        float ign = InterleavedGradientNoise(input.Position.xy + FrameIndex * 5.588238f);
        clip(albedo.a - (Mat.AlphaCutoff + (ign - 0.5f) * CutoutDitherWidth));
    }
    if (Mat.Clearcoat.x > 0.0f && Mat.Clearcoat.z > 0.5f)
        albedo.a = 1.0f;

    // Viewport overrides preserve alpha testing and never modify materials.
    // 2 = textured unlit, 3 = flat wireframe (rasterizer supplies triangle edges).
    if (Mat.Unlit > 1.5f)
    {
        float3 emission = MAT_TEXTURE(TEX_EMISSIVE).Sample(g_sampler, SlotUV(SLOT_EMISSIVE, input)).rgb
                        * Mat.EmissiveColor * Mat.EmissiveIntensity;
        o.color = float4(Mat.Unlit > 2.5f ? float3(0.65f, 0.75f, 0.85f) : albedo.rgb + emission, albedo.a);
        o.normal = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return o;
    }

    float roughness;
    float metallic;
    float3 F0;
#if FOX_TERRAIN
    roughness = max(saturate(terrainRoughness * Mat.RoughnessScale), 0.04f);
    metallic  = 0.0f;
    F0        = float3(0.04f, 0.04f, 0.04f);
#else
    // See MaterialData Workflow comment for how TEX_ROUGHNESS is read.
    float2 roughnessUV = SlotUV(SLOT_ROUGHNESS, input);
    float4 mrSample = MAT_TEXTURE(TEX_ROUGHNESS).Sample(g_sampler, roughnessUV);
    if (Mat.Workflow > 1.5f) // spec/gloss: RGB drives F0 directly, no metal term
    {
        float gloss = saturate(mrSample.a * Mat.GlossinessFactor);
        roughness = max(saturate((1.0f - gloss) * Mat.RoughnessScale), 0.04f);
        metallic  = 0.0f;
        F0        = mrSample.rgb;
    }
    else
    {
        float roughSample = Mat.Workflow > 0.5f ? mrSample.g : mrSample.r;
        roughness = max(saturate(roughSample * Mat.RoughnessScale), 0.04f);
        float metalSample = Mat.Workflow > 0.5f ? mrSample.b
                                            : MAT_TEXTURE(TEX_METALLIC).Sample(g_sampler, roughnessUV).r;
        metallic  = saturate(metalSample * Mat.Metallic);
        F0        = lerp(float3(0.04f, 0.04f, 0.04f), albedo.rgb, metallic);
    }
#endif
    // Projected decals: before the specular AA kernel, which then sees their normals.
    if ((g_decalMask.x | g_decalMask.y) != 0u)
    {
#if FOX_TERRAIN
        const bool specGloss = false;
#else
        const bool specGloss = Mat.Workflow > 1.5f;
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

#if FOX_PREPASS
    o.color  = float4(0.0f, 0.0f, 0.0f, 0.0f); // masked
    o.normal = float4(normalize(mul(N, (float3x3)View)) * 0.5f + 0.5f, roughness);
    return o;
#else

    // Clearcoat (KHR_materials_clearcoat): dielectric coat over the base PBR lobe using the
    // interpolated vertex normal. Branching on Clearcoat.x > 0 is uniform across the draw call.
    float3 Nv        = normalize(input.N) * faceSign;
    float  coat      = 0.0f;
    float  coatRough = 0.04f;
    float  baseAtten = 1.0f;
    if (Mat.Clearcoat.x > 0.0f)
    {
        uint  coatTexMask = (uint)(Mat.Clearcoat.w + 0.5f);
        float coatTex = 1.0f;
        if ((coatTexMask & 1u) != 0u)
        {
            float2 uv = SetUV(Mat.ClearcoatUV.x, input) * Mat.ClearcoatST[0].xy + Mat.ClearcoatST[0].zw;
            coatTex = MAT_TEXTURE(TEX_CLEARCOAT).Sample(g_sampler, uv).r;
        }
        float coatRoughTex = 1.0f;
        if ((coatTexMask & 2u) != 0u)
        {
            float2 uv = SetUV(Mat.ClearcoatUV.y, input) * Mat.ClearcoatST[1].xy + Mat.ClearcoatST[1].zw;
            coatRoughTex = MAT_TEXTURE(TEX_CLEARCOAT_ROUGHNESS).Sample(g_sampler, uv).g;
        }
        coat      = saturate(Mat.Clearcoat.x * coatTex * (Mat.Clearcoat.z > 0.5f ? albedoSampleAlpha : 1.0f));
        coatRough = max(saturate(Mat.Clearcoat.y * coatRoughTex), 0.04f);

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
    if (Mat.ReceiveShadows > 0.5f && DebugLightMode <= 0.5f)
    {
        if (NdotLg <= 0.0f && Mat.ExtraParams.x <= 0.5f)
        {
            // Geometric back-faces are self-shadowed (prevents normal-map light leaks).
            shadow = 0.0f;
        }
        else if (input.ViewZ < CascadeInfo.z &&
                 (Mat.DebugShadow > 0.5f || dot(LightColor, LightColor) > 0.0f))
        {
            int cascade = 3;
            float prevSplit = 0.0f;
            float nextSplit = CascadeSplits.w;
            if (input.ViewZ < CascadeSplits.x)
            {
                cascade   = 0;
                prevSplit = 0.0f;
                nextSplit = CascadeSplits.x;
            }
            else if (input.ViewZ < CascadeSplits.y)
            {
                cascade   = 1;
                prevSplit = CascadeSplits.x;
                nextSplit = CascadeSplits.y;
            }
            else if (input.ViewZ < CascadeSplits.z)
            {
                cascade   = 2;
                prevSplit = CascadeSplits.y;
                nextSplit = CascadeSplits.z;
            }

            // Temporal IGN seed when TAA/FSR is active; static screen-space IGN otherwise.
            float temporalOffset = (CascadeInfo.w > 0.5f) ? (FrameIndex * 5.588238f) : 0.0f;
            float ign      = InterleavedGradientNoise(input.Position.xy + temporalOffset);
            float rotAngle = ign * 6.2831853f;
            float NdotLgSat = saturate(NdotLg);

            // 10% transition zone at the far end of cascades 0..2.
            float blendT = 0.0f;
            if (cascade < 3)
            {
                float span       = max(nextSplit - prevSplit, 1e-4f);
                float blendStart = nextSplit - span * 0.10f;
                blendT = saturate((input.ViewZ - blendStart) / (span * 0.10f));
            }

            if (blendT > 0.0f && cascade < 3)
            {
                if (CascadeInfo.w > 0.5f)
                {
                    // Under TAA/FSR, IGN-dithered cascade switch gives zero extra shadow taps.
                    int pick = (ign < blendT) ? (cascade + 1) : cascade;
                    shadow = SampleCascadeVogelPCF(pick, input.WorldPos, gN, NdotLgSat, rotAngle);
                }
                else
                {
                    float s0 = SampleCascadeVogelPCF(cascade,     input.WorldPos, gN, NdotLgSat, rotAngle);
                    float s1 = SampleCascadeVogelPCF(cascade + 1, input.WorldPos, gN, NdotLgSat, rotAngle);
                    shadow = lerp(s0, s1, blendT);
                }
            }
            else
            {
                shadow = SampleCascadeVogelPCF(cascade, input.WorldPos, gN, NdotLgSat, rotAngle);
            }

            // Smooth far fade-out over the last 12% of the shadow range.
            if (input.ViewZ > CascadeInfo.y)
            {
                float fade = smoothstep(CascadeInfo.y, CascadeInfo.z, input.ViewZ);
                shadow = lerp(shadow, 1.0f, fade);
            }
        }
    }
#if FOX_PREPASSED
    shadow *= LoadVisibility(g_contactShadow, input.Position.xy);
#endif
    if (DebugLightMode > 0.5f) shadow = 1.0f;

    // IBL ambient, darkened by baked and screen-space occlusion; direct light never is.
    float ao = 1.0f;
    if (Mat.SlotFlags.x > 0.5f)
    {
        float2 occlusion = MAT_TEXTURE(TEX_OCCLUSION).Sample(g_sampler, SlotUV(SLOT_OCCLUSION, input)).rg;
        ao = lerp(1.0f, Mat.SlotFlags.w > 0.5f ? occlusion.g : occlusion.r, Mat.OcclusionStrength);
    }
    float3 ibl = IBL(N, V, input.WorldPos, albedo.rgb, roughness, metallic, F0);
    if (Mat.Clearcoat.x > 0.0f)
        ibl = ibl * baseAtten + coat * ClearcoatIBL(Nv, V, input.WorldPos, coatRough);
#if FOX_PREPASSED
    ao *= LoadVisibility(g_ambientVisibility, input.Position.xy);
#endif
    float3 color = ibl * ao;

    // Directional light (Cook-Torrance)
    float3 sunBase = CookTorrance(N, V, L, albedo.rgb, roughness, metallic, F0);
    float3 sunTerm = LightColor * (Mat.Clearcoat.x > 0.0f
        ? (sunBase * baseAtten + coat * ClearcoatSpecular(Nv, V, L, coatRough))
        : sunBase);
    // Billboard foliage: wrapped (half-Lambert) diffuse stands in for sunlight
    // passing through the leaves, so cards facing away from the sun are not
    // black. Equal to Lambert when the card faces the sun; never below it.
    if (Mat.ExtraParams.x > 0.5f)
    {
        float wrap = saturate(dot(N, L) * 0.5f + 0.5f);
        sunTerm += LightColor * albedo.rgb * (1.0f - metallic) / PI * (wrap - NdotL);
    }
    color += shadow * sunTerm;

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
        if (Mat.ReceiveShadows > 0.5f)
        {
            if (dot(gN, PL) <= 0.0f && Mat.ExtraParams.x <= 0.5f)
            {
                ptShadow = (PointLights[i].ShadowTiles0.x >= 0 || PointLights[i].ShadowTiles0.y >= 0 ||
                            PointLights[i].ShadowTiles0.z >= 0 || PointLights[i].ShadowTiles0.w >= 0 ||
                            PointLights[i].ShadowTiles1.x >= 0 || PointLights[i].ShadowTiles1.y >= 0) ? 0.0f : 1.0f;
            }
            else
            {
                ptShadow = SamplePointShadowVogelPCF(
                    PointLights[i], input.WorldPos, gN, PL, d, localRotAngle);
            }
        }

        float3 ptBase = CookTorrance(N, V, PL, albedo.rgb, roughness, metallic, F0);
        if (Mat.Clearcoat.x > 0.0f)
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
                if (Mat.ReceiveShadows > 0.5f && sl.ShadowTile >= 0)
                {
                    if (dot(gN, SL) <= 0.0f && Mat.ExtraParams.x <= 0.5f)
                        spotShadow = 0.0f;
                    else
                        spotShadow = SampleLocalShadowVogelPCF(
                            sl.ShadowTile, input.WorldPos, gN, SL, dist, localRotAngle);
                }

                float3 spotBase = CookTorrance(N, V, SL, albedo.rgb, roughness, metallic, F0);
                if (Mat.Clearcoat.x > 0.0f)
                    color += spotShadow * cone * distAtten * sl.Color
                           * (spotBase * baseAtten + coat * ClearcoatSpecular(Nv, V, SL, coatRough));
                else
                    color += spotShadow * cone * distAtten * sl.Color * spotBase;
            }
        }
    }

    if (Mat.DebugShadow > 0.5f)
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
    float3 emissive = MAT_TEXTURE(TEX_EMISSIVE).Sample(g_sampler, SlotUV(SLOT_EMISSIVE, input)).rgb;
    float emissiveSum = emissive.r + emissive.g + emissive.b;
    if (emissiveSum > 0.001f)
    {
        float overRef = PreExposure / max(SelfLitRefExposure, 1e-8f);
        float selfLit = overRef > 1.0f ? pow(overRef, saturate(Mat.ExtraParams.y) - 1.0f) : 1.0f;
        color += emissive * Mat.EmissiveColor * (Mat.EmissiveIntensity * selfLit);
    }

    o.color  = float4(color * PreExposure, albedo.a);
    o.normal = float4(normalize(mul(N, (float3x3)View)) * 0.5f + 0.5f, roughness);
    return o;
#endif
}
