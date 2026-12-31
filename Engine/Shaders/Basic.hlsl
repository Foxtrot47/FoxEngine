// Basic.hlsl — forward PBR + equirectangular IBL + directional/point shadows.
// The shading itself is in the includes. Registers here and there: b0=ViewCB, b1=LightCB, b2=PointLightCB,
//            b4=ForwardShadowCB, b5=SpotLightCB, b6=CSMCB, b7=PlanarReflectionCB, b9=ReflectionProbeCB
//            t3=shadowMap, t4=irradiance, t5-t6=local shadows, t8=probe irradiance, t10=prefiltered environment,
//            t11=BRDF LUT, t12=planar reflection, t13=ambient visibility, t14=contact shadow (FOX_PREPASSED),
//            b8, t21, t22=far sun shadow, b11, t20=cabin distance field,
//            t28=reflection probe array, t29=instances, t30=projected decals, t31=decal albedo array,
//            t32=decal normal array, t33=materials; set 1=every material texture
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
#include "Cabin.hlsli"
#include "Environment.hlsli"
#include "Lights.hlsli"
#include "Material.hlsli"

cbuffer ViewCB : register(b0)
{
    row_major matrix View;
    row_major matrix Projection;
    row_major matrix ViewProjNoJitter;  // current frame, no TAA jitter
    row_major matrix PrevViewProj;      // last frame, no TAA jitter
};

#if FOX_PREPASSED
Texture2D<float>               g_ambientVisibility  : register(t13); // GTAO or SSAO: ambient light only
Texture2D<float>               g_contactShadow      : register(t14); // sunlight only
Texture2D<float4>              g_rayReflections     : register(t15); // YCoCg x RayReflectionExposure (RayReflections.hlsl)
Texture2D<float>               g_rayReflectionZ     : register(t16); // view depth of the surface they are for
#endif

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
        o.N = normalize(mul(input.Normal,    NormalMatrix(m3)));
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

struct PSOut
{
    float4 color    : SV_TARGET0;
    float4 normal   : SV_TARGET1;  // view-space normal (xyz) + roughness (w)
    float2 velocity : SV_TARGET2;  // UV-space motion, current - previous
};

float2 ComputeVelocity(float4 currClip, float4 prevClip)
{
    if (prevClip.w == 0.0f) // it was in the camera's plane
        return 0.0f;
    float2 currNDC = currClip.xy / currClip.w;
    float2 prevNDC = prevClip.xy / prevClip.w;
    return (currNDC - prevNDC) * float2(0.5f, -0.5f);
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

#if FOX_PREPASSED
// The light a lobe receives, with its occlusion: by rays where they were traced, else from the probes.
float3 ReflectedLight(float3 light, float ao, float roughness, float viewZ, float2 position)
{
    light *= ao;
    if (roughness >= RayReflectionLimit)
        return light;
    const int3 pixel = int3(int2(position), 0);
    // Glass is drawn over the surface that was traced.
    if (abs(g_rayReflectionZ.Load(pixel) - viewZ) > 0.002f + 0.002f * viewZ)
        return light;
    const float3 c = g_rayReflections.Load(pixel).rgb;
    const float3 traced = max(float3(c.x - c.z + c.y, c.x + c.z, c.x - c.z - c.y), 0.0f) / max(RayReflectionExposure, 1e-8f);
    return lerp(traced, light, smoothstep(0.75f * RayReflectionLimit, RayReflectionLimit, roughness));
}
#endif

SurfaceInput MakeSurfaceInput(PSIn input, bool isFrontFace)
{
    SurfaceInput i;
    i.WorldPos  = input.WorldPos;
    i.TexCoord  = input.TexCoord;
    i.TexCoord1 = input.TexCoord1;
    i.TexCoord2 = input.TexCoord2;
    i.T = input.T;
    i.B = input.B;
    i.N = input.N;
    i.Color = input.Color;
    // Two-sided surfaces are lit on the side seen. Billboards already face the camera.
    i.FaceSign = (isFrontFace || Mat.ExtraParams.x > 0.5f) ? 1.0f : -1.0f;
    i.dPdx = ddx(input.WorldPos);
    i.dPdy = ddy(input.WorldPos);
    i.Density = 0.0f;
    // The vertex shader expanded the card along T, the camera-facing right.
    i.CardBase = input.WorldPos - input.T * input.TexCoord2.x - float3(0.0f, input.TexCoord2.y, 0.0f);
    return i;
}

// Geometric specular AA: widens roughness where the normal changes faster than a pixel, so
// sub-pixel highlights stop shimmering (thin bars, high-curvature edges). Kaplanyan-style
// normal-variance kernel.
float FilterRoughness(float roughness, float3 n)
{
    const float3 dndx = ddx(n);
    const float3 dndy = ddy(n);
    const float  variance = dot(dndx, dndx) + dot(dndy, dndy);
    return sqrt(saturate(roughness * roughness + min(2.0f * variance, 0.18f)));
}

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

    const SurfaceInput point = MakeSurfaceInput(input, isFrontFace);
    Surface s = EvaluateSurface(point, FOX_TERRAIN != 0);

    // Alpha test (cutout): discard fragments below threshold. A temporal resolve
    // (TAA/FSR) lets the threshold move per pixel and frame, trading the hard
    // edge for stable dithered coverage instead of crawling holes.
    if (Mat.AlphaCutoff > 0.0f)
    {
        float ign = InterleavedGradientNoise(input.Position.xy + FrameIndex * 5.588238f);
        clip(s.AlphaTest - (Mat.AlphaCutoff + (ign - 0.5f) * CutoutDitherWidth));
    }

    // Viewport overrides preserve alpha testing and never modify materials.
    // 2 = textured unlit, 3 = flat wireframe (rasterizer supplies triangle edges).
    if (Mat.Unlit > 1.5f)
    {
        const float3 emission = SurfaceEmission(point) * Mat.EmissiveIntensity;
        o.color = float4(Mat.Unlit > 2.5f ? float3(0.65f, 0.75f, 0.85f) : s.Albedo + emission, s.Alpha);
        o.normal = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return o;
    }

    const float3 V = normalize(CameraPos - input.WorldPos);
    // A wave facing away from the eye would mirror what is below the horizon.
    if (Mat.ExtraParams.w > 0.5f)
        s.N = normalize(s.N + V * max(0.02f - dot(s.N, V), 0.0f));
    s.Roughness = FilterRoughness(s.Roughness, s.N);
    o.normal = float4(normalize(mul(s.N, (float3x3)View)) * 0.5f + 0.5f, s.Roughness);
#if FOX_PREPASS
    // Rays follow the smoother lobe.
    if (RayReflectionLimit > 0.0f && Mat.Clearcoat.x > 0.0f)
        o.normal = float4(normalize(mul(s.Ng, (float3x3)View)) * 0.5f + 0.5f, FilterRoughness(s.CoatRoughness, s.Ng));
    o.color  = float4(0.0f, 0.0f, 0.0f, 0.0f); // masked
    return o;
#else
    if (Mat.Clearcoat.x > 0.0f)
        s.CoatRoughness = FilterRoughness(s.CoatRoughness, s.Ng);

    const float3 L = normalize(LightDir);
    float shadow = DebugLightMode > 0.5f ? 1.0f : SunShadow(s, L, input.ViewZ, input.Position.xy);
    // Ambient light is darkened by baked and screen-space occlusion; direct light never is.
    float ao = SurfaceOcclusion(point);
#if FOX_PREPASSED
    if (DebugLightMode <= 0.5f)
        shadow *= LoadVisibility(g_contactShadow, input.Position.xy);
    ao *= LoadVisibility(g_ambientVisibility, input.Position.xy);
#endif

    const bool coated = Mat.Clearcoat.x > 0.0f;
    const ProbeLight probes = SurfaceProbes(s.N, V, s.WorldPos, s.Roughness);
    float3 light = SpecularLight(s.N, V, s.WorldPos, s.Roughness, probes);
    float  fill  = 1.0f;
    if (Mat.ExtraParams.z > 0.5f)
    {
        light *= CabinReflection(s.WorldPos, s.N, reflect(-V, s.N), s.Roughness);
        fill   = lerp(CABIN_FILL, 1.0f, probes.Cover); // the light probes know what the cabin bounces
    }
#if FOX_PREPASSED
    light = coated ? light * ao : ReflectedLight(light, ao, s.Roughness, input.ViewZ, input.Position.xy);
#else
    light *= ao;
#endif
    float3 ambient = DiffuseIBL(s.N, V, s.WorldPos, s.Albedo, s.Roughness, s.Metallic, s.F0, probes) * (ao * fill) +
                     light * SpecularWeight(s.N, V, s.Roughness, s.F0);
    if (coated)
    {
        float3 coat = SpecularLight(s.Ng, V, s.WorldPos, s.CoatRoughness, SurfaceProbes(s.Ng, V, s.WorldPos, s.CoatRoughness));
#if FOX_PREPASSED
        coat = ReflectedLight(coat, ao, s.CoatRoughness, input.ViewZ, input.Position.xy);
#else
        coat *= ao;
#endif
        ambient = ambient * CoatAttenuation(s, V) + s.Coat * coat * SpecularWeight(s.Ng, V, s.CoatRoughness, 0.04f);
    }
    float3 color = ambient + shadow * SunLight(s, V, L) + LocalLights(s, V, input.Position.xy);

    // Debug views.
    if (Mat.DebugShadow > 0.5f || DebugLightMode > 1.5f)
    {
        const float value = Mat.DebugShadow > 0.5f ? shadow
                          : DebugLightMode > 2.5f ? s.Roughness : max(dot(s.N, L), 0.0f);
        o.color  = float4(value.xxx, 1.0f);
        o.normal = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return o;
    }

    // Emission feeds into bloom. Above the self-lit reference exposure only (P / ref)^weight of
    // the extra exposure reaches it (ToneMap::SelfLitScale), so lamps do not bloom over a dark frame.
    const float overRef = PreExposure / max(SelfLitRefExposure, 1e-8f);
    const float selfLit = overRef > 1.0f ? pow(overRef, saturate(Mat.ExtraParams.y) - 1.0f) : 1.0f;
    color += SurfaceEmission(point) * (Mat.EmissiveIntensity * selfLit);

    o.color = float4(color * PreExposure, s.Alpha);
    return o;
#endif
}
