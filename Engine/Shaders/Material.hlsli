// The scene's instance and material tables, and what a material is at a point of a surface.
#ifndef FOX_MATERIAL_HLSLI
#define FOX_MATERIAL_HLSLI

#include "Frame.hlsli"

// What turns normals when `m` places an object: the cofactor matrix, which keeps them square to
// unevenly scaled surfaces. The sign keeps them on their side when the object is mirrored.
float3x3 NormalMatrix(float3x3 m)
{
    const float3 yz = cross(m[1], m[2]);
    const float  side = dot(m[0], yz) < 0.0f ? -1.0f : 1.0f;
    return float3x3(yz, cross(m[2], m[0]), cross(m[0], m[1])) * side;
}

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
    float4 TerrainScale;   // uv scale of terrain layers A-D
    float4 TerrainParams;  // x layerCount, y albedoAlphaIsRoughness, z overlayStrength, w overlay uvSet
    float4 TerrainParams2; // x splat uvSet, y uv sets of layers A-D (2 bits each, 3 = world X/Z)
    float4 TerrainST;      // xy splat uv scale, zw overlay uv scale
    float4 Clearcoat;      // x factor, y roughness, z maskFromAlbedoAlpha, w hasTextures bitmask (1 coat, 2 rough)
    float4 ClearcoatST[2]; // 0 coat, 1 coat roughness: xy scale, zw offset
    float4 ClearcoatUV;    // x coat uv set, y coat-roughness uv set
    float4 ExtraParams; // x = 1 cylindrical billboard (VS: TexCoord2 is the card offset), y emissive exposure weight, z = 1 inside a cabin (Cabin.hlsli), w = 1 water
    uint   Textures[20];   // indices into g_textures, see TEX_*; 0 = none, reads zero
};
StructuredBuffer<MaterialData> g_materials : register(t33);
// Every material texture (Device::TextureIndex). Slang ignores the set unless both annotations name it.
[[vk::binding(0, 1)]] Texture2D g_textures[] : register(t0, space1);

static uint  g_materialIndex; // set before anything below runs
#define Mat g_materials[g_materialIndex]
// Neighbouring rays hit different materials, which their shaders must announce (RayScene.hlsli).
#ifndef MATERIAL_TEXTURE_INDEX
#define MATERIAL_TEXTURE_INDEX(index) index
#endif
#define MAT_TEXTURE(slot) g_textures[MATERIAL_TEXTURE_INDEX(Mat.Textures[slot])]
// How the material's textures are read. `density`: how far uv moves per metre, for shaders without
// derivatives (ray hits), which define their own before the first include.
#ifndef SAMPLE_MATERIAL
#define SAMPLE_MATERIAL(slot, uv, density) MAT_TEXTURE(slot).Sample(g_sampler, uv)
#endif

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

SamplerState g_sampler : register(s0);

// MaterialData slot indices (SlotST / SlotUVA / SlotUVB order).
static const int SLOT_ALBEDO        = 0;
static const int SLOT_NORMAL        = 1;
static const int SLOT_ROUGHNESS     = 2;
static const int SLOT_EMISSIVE      = 3;
static const int SLOT_OCCLUSION     = 4;
static const int SLOT_DETAIL_ALBEDO = 5;
static const int SLOT_DETAIL_NORMAL = 6;

// A point on a triangle: interpolated vertex data, in world space.
struct SurfaceInput
{
    float3 WorldPos;
    float2 TexCoord, TexCoord1, TexCoord2;
    float3 T, B, N;     // not normalised
    float4 Color;
    float  FaceSign;    // -1 on the back of a two-sided surface
    float3 dPdx, dPdy;  // of WorldPos: the footprint decals are filtered with
    float3 Density;     // how far each texture coordinate moves per metre; ray hits only
    float3 CardBase;    // a billboard's base point; TexCoord2 is the offset from it
};

// The material there, before any lighting.
struct Surface
{
    float3 WorldPos;
    float3 N;           // shading normal
    float3 Ng;          // vertex normal: shadows, clearcoat
    float3 Albedo;
    float  Alpha;
    float  AlphaTest;   // compared with Mat.AlphaCutoff
    float  Roughness, Metallic;
    float3 F0;
    float  Coat, CoatRoughness;
    float3 CardBase;    // billboards: SurfaceInput's CardBase and TexCoord2
    float2 CardOffset;
};

// Vertex UV set 0..2 (TEXCOORD0..2), or 3 = world planar (WorldPos.xz).
float2 SetUV(float set, SurfaceInput i)
{
    return set > 2.5f ? i.WorldPos.xz
         : (set > 1.5f ? i.TexCoord2 : (set > 0.5f ? i.TexCoord1 : i.TexCoord));
}

// Texture coordinate of one material slot: its UV set, then uv * scale + offset.
float2 SlotUV(int slot, SurfaceInput i)
{
    float set = (slot < 4 ? Mat.SlotUVA : Mat.SlotUVB)[slot & 3];
    return SetUV(set, i) * Mat.SlotST[slot].xy + Mat.SlotST[slot].zw;
}

float SetDensity(float set, SurfaceInput i)
{
    return set > 2.5f ? 1.0f : (set > 1.5f ? i.Density.z : (set > 0.5f ? i.Density.y : i.Density.x));
}

float ScaledDensity(float density, float2 scale) { return density * sqrt(abs(scale.x * scale.y)); }

float SlotDensity(int slot, SurfaceInput i)
{
    return ScaledDensity(SetDensity((slot < 4 ? Mat.SlotUVA : Mat.SlotUVB)[slot & 3], i), Mat.SlotST[slot].xy);
}

// Sampling a tangent-space normal map (RG, reconstructed Z).
float3 SampleTangentNormal(uint slot, float2 uv, float density)
{
    float2 rg = SAMPLE_MATERIAL(slot, uv, density).rg * 2.0f - 1.0f;
    return float3(rg, sqrt(saturate(1.0f - dot(rg, rg))));
}

// UV set of terrain layer `index`.
float TerrainSet(uint index) { return (float)(((uint)Mat.TerrainParams2.y >> (2u * index)) & 3u); }

float4 SampleTerrainAlbedo(uint index, SurfaceInput i)
{
    const float set = TerrainSet(index);
    return SAMPLE_MATERIAL(TEX_TERRAIN_ALBEDO + index, SetUV(set, i) * Mat.TerrainScale[index],
                           SetDensity(set, i) * Mat.TerrainScale[index]);
}

float3 SampleTerrainNormal(uint index, SurfaceInput i)
{
    const float set = TerrainSet(index);
    return SampleTangentNormal(TEX_TERRAIN_NORMAL + index, SetUV(set, i) * Mat.TerrainScale[index],
                               SetDensity(set, i) * Mat.TerrainScale[index]);
}

// Layered terrain: layer i tiles world X/Z or a UV set, times TerrainScale[i]; the result starts at
// layer A and lerps toward B, C, D by the splat's R, G, B. Tangent-space layer normals
// blend with the same weights and are UDN-applied onto the vertex TBN. The overlay
// multiplies the colour: w = strength * overlay.a, rgb *= 1 - w + w * overlay.rgb.
void SampleTerrain(SurfaceInput i, out float4 albedo, out float3 normalTS)
{
    albedo   = SampleTerrainAlbedo(0, i);
    float3 n = SampleTerrainNormal(0, i);
    if (Mat.TerrainParams.x > 1.5f)
    {
        float3 splat = SAMPLE_MATERIAL(TEX_SPLAT, SetUV(Mat.TerrainParams2.x, i) * Mat.TerrainST.xy,
                                       ScaledDensity(SetDensity(Mat.TerrainParams2.x, i), Mat.TerrainST.xy)).rgb;
        albedo = lerp(albedo, SampleTerrainAlbedo(1, i), splat.r);
        n      = lerp(n, SampleTerrainNormal(1, i), splat.r);
        if (Mat.TerrainParams.x > 2.5f)
        {
            albedo = lerp(albedo, SampleTerrainAlbedo(2, i), splat.g);
            n      = lerp(n, SampleTerrainNormal(2, i), splat.g);
        }
        if (Mat.TerrainParams.x > 3.5f)
        {
            albedo = lerp(albedo, SampleTerrainAlbedo(3, i), splat.b);
            n      = lerp(n, SampleTerrainNormal(3, i), splat.b);
        }
    }
    if (Mat.TerrainParams.z > 0.0f)
    {
        float4 overlay = SAMPLE_MATERIAL(TEX_OVERLAY, SetUV(Mat.TerrainParams.w, i) * Mat.TerrainST.zw,
                                         ScaledDensity(SetDensity(Mat.TerrainParams.w, i), Mat.TerrainST.zw));
        float  w       = Mat.TerrainParams.z * overlay.a;
        albedo.rgb    *= 1.0f - w + w * overlay.rgb;
    }
    normalTS = normalize(n);
}

#include "Decals.hlsli"

// Water: four sizes of the normal map's waves drift over world X/Z in different directions.
// Waves smaller than a pixel become roughness, so far water keeps a broad sun glitter
// instead of turning into a mirror.
void SampleWater(SurfaceInput i, out float3 N, inout float roughness)
{
    static const float3 LAYERS[4] = { // x tiles per metre, yz drift in m/s
        float3(0.29f, 0.35f, 0.22f), float3(0.17f, -0.28f, 0.31f),
        float3(0.043f, 0.8f, -0.35f), float3(0.011f, -0.6f, -1.1f) };
    static const float SLOPE[4] = { 0.10f, 0.10f, 0.09f, 0.06f };

    const float footprint = max(length(i.dPdx.xz), length(i.dPdy.xz));
    float2 slope = 0.0f;
    float  lost  = 0.0f;
    [unroll] for (int layer = 0; layer < 4; ++layer)
    {
        const float2 uv = (i.WorldPos.xz + LAYERS[layer].yz * Time) * LAYERS[layer].x;
        slope += (SAMPLE_MATERIAL(TEX_NORMAL, uv, LAYERS[layer].x).rg * 2.0f - 1.0f) * SLOPE[layer];
        lost  += SLOPE[layer] * SLOPE[layer] * saturate(footprint * LAYERS[layer].x * 4.0f);
    }
    N = normalize(float3(slope.x, 1.0f, slope.y));
    roughness = sqrt(saturate(roughness * roughness + 0.5f * sqrt(lost)));
}

// terrain: MaterialKind::Terrain, which has layers instead of the base textures.
Surface EvaluateSurface(SurfaceInput i, bool terrain)
{
    // Normal map → world-space N; the detail normal is UDN-blended in tangent space.
    float4 albedo;
    float3 tbn_n;
    float  terrainRoughness = 1.0f;
    if (terrain)
    {
        SampleTerrain(i, albedo, tbn_n);
        // Terrain layer alpha is roughness data (or unused), never opacity.
        terrainRoughness = Mat.TerrainParams.y > 0.5f ? albedo.a : 1.0f;
        albedo.a = 1.0f;
    }
    else
    {
        tbn_n  = SampleTangentNormal(TEX_NORMAL, SlotUV(SLOT_NORMAL, i), SlotDensity(SLOT_NORMAL, i));
        albedo = SAMPLE_MATERIAL(TEX_ALBEDO, SlotUV(SLOT_ALBEDO, i), SlotDensity(SLOT_ALBEDO, i));
    }
    if (Mat.SlotFlags.z > 0.5f)
    {
        float3 detailN = SampleTangentNormal(TEX_DETAIL_NORMAL, SlotUV(SLOT_DETAIL_NORMAL, i), SlotDensity(SLOT_DETAIL_NORMAL, i));
        tbn_n = normalize(float3(tbn_n.xy + detailN.xy * Mat.SlotUVB.w, tbn_n.z));
    }
    float3x3 TBN  = float3x3(normalize(i.T), normalize(i.B), normalize(i.N));
    // World-planar normal maps (UV set 3) align T with +world X (+u) and B with +world Z (+v).
    if (!terrain && Mat.SlotUVA.y > 2.5f)
    {
        float3 N0 = normalize(i.N);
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
    float3 N        = normalize(mul(tbn_n, TBN)) * i.FaceSign;
    // A zero T or B (bad importer tangents) makes N NaN and the pixel black.
    if (dot(i.T, i.T) < 1e-12f || dot(i.B, i.B) < 1e-12f ||
        !(dot(N, N) > 0.5f))
        N = normalize(i.N) * i.FaceSign;

    float albedoSampleAlpha = albedo.a;
    // Vertex colour tint: 1 = multiply RGB, 2 = albedo-alpha mask (alpha is mask, not opacity),
    // 3 = multiply RGBA (ribbon/skidmark decals fading alpha per vertex).
    if (Mat.TintParams.x > 2.5f)
    {
        albedo *= i.Color;
    }
    else if (Mat.TintParams.x > 1.5f)
    {
        albedo.rgb *= lerp(float3(1.0f, 1.0f, 1.0f), i.Color.rgb, albedo.a);
        albedo.a = 1.0f;
    }
    else if (Mat.TintParams.x > 0.5f)
    {
        albedo.rgb *= i.Color.rgb;
    }
    // Detail albedo (sRGB rgb, linear alpha):
    // 0 = overlay (scaled by TintParams.w = 1 / neutral), 1 = multiply, 2 = alphaBlend.
    // Albedo alpha is never changed by detail.
    if (Mat.SlotFlags.y > 0.5f)
    {
        float4 detail = SAMPLE_MATERIAL(TEX_DETAIL_ALBEDO, SlotUV(SLOT_DETAIL_ALBEDO, i), SlotDensity(SLOT_DETAIL_ALBEDO, i));
        float  s      = Mat.TintParams.z;
        if (Mat.TintParams.y > 1.5f)
            albedo.rgb = lerp(albedo.rgb, detail.rgb, saturate(detail.a * s));
        else if (Mat.TintParams.y > 0.5f)
            albedo.rgb *= lerp(float3(1.0f, 1.0f, 1.0f), detail.rgb, s);
        else
            albedo.rgb *= lerp(float3(1.0f, 1.0f, 1.0f), detail.rgb * Mat.TintParams.w, s);
    }
    albedo.rgb     *= Mat.AlbedoTint;

    const float alphaTest = albedo.a;
    if (Mat.Clearcoat.x > 0.0f && Mat.Clearcoat.z > 0.5f)
        albedo.a = 1.0f;

    float roughness;
    float metallic;
    float3 F0;
    if (terrain)
    {
        roughness = max(saturate(terrainRoughness * Mat.RoughnessScale), 0.04f);
        metallic  = 0.0f;
        F0        = float3(0.04f, 0.04f, 0.04f);
    }
    else
    {
        // See MaterialData Workflow comment for how TEX_ROUGHNESS is read.
        float2 roughnessUV = SlotUV(SLOT_ROUGHNESS, i);
        float4 mrSample = SAMPLE_MATERIAL(TEX_ROUGHNESS, roughnessUV, SlotDensity(SLOT_ROUGHNESS, i));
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
                                                : SAMPLE_MATERIAL(TEX_METALLIC, roughnessUV, SlotDensity(SLOT_ROUGHNESS, i)).r;
            metallic  = saturate(metalSample * Mat.Metallic);
            F0        = lerp(float3(0.04f, 0.04f, 0.04f), albedo.rgb, metallic);
        }
    }
    if (Mat.ExtraParams.w > 0.5f)
    {
        SampleWater(i, N, roughness);
        F0 = float3(0.02f, 0.02f, 0.02f);
    }
    // Projected decals: before the specular AA kernel, which then sees their normals.
    if ((g_decalMask.x | g_decalMask.y) != 0u && Mat.Unlit <= 0.5f) // the unlit view shows the bare material
    {
        const bool specGloss = !terrain && Mat.Workflow > 1.5f;
        if (ApplyDecals(i.WorldPos, i.dPdx, i.dPdy, normalize(i.N) * i.FaceSign, specGloss,
                        albedo.rgb, N, roughness, metallic, F0) && !specGloss)
            F0 = lerp(float3(0.04f, 0.04f, 0.04f), albedo.rgb, metallic);
        roughness = max(roughness, 0.04f);
    }

    Surface s;
    s.WorldPos  = i.WorldPos;
    s.N         = N;
    s.Ng        = normalize(i.N) * i.FaceSign;
    s.Albedo    = albedo.rgb;
    s.Alpha     = albedo.a;
    s.AlphaTest = alphaTest;
    s.Roughness = roughness;
    s.Metallic  = metallic;
    s.F0        = F0;
    s.CardBase   = i.CardBase;
    s.CardOffset = i.TexCoord2;

    // Clearcoat (KHR_materials_clearcoat): a dielectric coat over the base, along the vertex normal.
    s.Coat          = 0.0f;
    s.CoatRoughness = 0.04f;
    if (Mat.Clearcoat.x > 0.0f)
    {
        const uint coatTexMask = (uint)(Mat.Clearcoat.w + 0.5f);
        float coatTex = 1.0f;
        if ((coatTexMask & 1u) != 0u)
            coatTex = SAMPLE_MATERIAL(TEX_CLEARCOAT, SetUV(Mat.ClearcoatUV.x, i) * Mat.ClearcoatST[0].xy + Mat.ClearcoatST[0].zw,
                                      ScaledDensity(SetDensity(Mat.ClearcoatUV.x, i), Mat.ClearcoatST[0].xy)).r;
        float coatRoughTex = 1.0f;
        if ((coatTexMask & 2u) != 0u)
            coatRoughTex = SAMPLE_MATERIAL(TEX_CLEARCOAT_ROUGHNESS, SetUV(Mat.ClearcoatUV.y, i) * Mat.ClearcoatST[1].xy + Mat.ClearcoatST[1].zw,
                                      ScaledDensity(SetDensity(Mat.ClearcoatUV.y, i), Mat.ClearcoatST[1].xy)).g;
        s.Coat          = saturate(Mat.Clearcoat.x * coatTex * (Mat.Clearcoat.z > 0.5f ? albedoSampleAlpha : 1.0f));
        s.CoatRoughness = max(saturate(Mat.Clearcoat.y * coatRoughTex), 0.04f);
    }
    return s;
}

// Baked occlusion of ambient light.
float SurfaceOcclusion(SurfaceInput i)
{
    if (Mat.SlotFlags.x <= 0.5f)
        return 1.0f;
    const float2 occlusion = SAMPLE_MATERIAL(TEX_OCCLUSION, SlotUV(SLOT_OCCLUSION, i), SlotDensity(SLOT_OCCLUSION, i)).rg;
    return lerp(1.0f, Mat.SlotFlags.w > 0.5f ? occlusion.g : occlusion.r, Mat.OcclusionStrength);
}

// The emissive map times its colour, without the intensity. Near-black texels (compression
// noise) stay black, however strong the lamp.
float3 SurfaceEmission(SurfaceInput i)
{
    const float3 emissive = SAMPLE_MATERIAL(TEX_EMISSIVE, SlotUV(SLOT_EMISSIVE, i), SlotDensity(SLOT_EMISSIVE, i)).rgb;
    return emissive.r + emissive.g + emissive.b > 0.001f ? emissive * Mat.EmissiveColor : float3(0.0f, 0.0f, 0.0f);
}

#endif
