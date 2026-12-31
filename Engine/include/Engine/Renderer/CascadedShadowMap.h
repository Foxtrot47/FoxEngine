#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/Frustum.h"
#include "Engine/Renderer/ShadowBatcher.h"
#include "Engine/Renderer/ShadowMaterial.h"
namespace SE {

static constexpr int CSM_NUM_CASCADES = 4;

// The level's own meshes are cached per cascade, addressed by world texel modulo the map size:
// camera movement draws only the strips it exposes, and each frame copies the cache into the
// cascade and draws the moving casters on top. The cached light direction follows the sun in
// small steps, one cascade per frame.
class CascadedShadowMap
{
public:
    bool Init(Rhi::Device& device, uint32_t resolution = 2048);

    // Compute cascade split distances and per-cascade light view-projection matrices.
    void Update(DirectX::XMFLOAT3 lightDir,
                DirectX::XMMATRIX cameraView,
                DirectX::XMMATRIX cameraProj,
                float cameraNear, float cameraFar);

    // Forgets the cached static depth and what the cascades' size remembers of earlier frames: for
    // casters replaced behind the same addresses, and for repeatable captures.
    void Reset()
    {
        for (StaticCache& cache : m_cache)
            cache = {};
    }

    // Brings the cascades up to date; outside render passes. Returns the number of draws.
    uint32_t Render(Rhi::Device& device, ShadowBatcher& batcher, const ShadowCasterList& casters);

    // Lightweight single-cascade 512x512 sun shadow pass for reflection probe captures
    // (64x fewer pixels than 4x2048^2). Bind() then binds it instead of the
    // cascades until EndProbeShadows().
    uint32_t RenderProbeShadow(Rhi::Device& device, ShadowBatcher& batcher,
                               const ShadowCasterList& casters,
                               DirectX::XMFLOAT3 lightDir,
                               DirectX::XMMATRIX probeView, DirectX::XMMATRIX probeProj,
                               float nearZ, float maxRange);
    void EndProbeShadows() { m_probeMode = false; }

    // Adds the cascade array (t3), sampler (s1) and CSM cbuffer (b6) of the lit pass; before it begins.
    // temporalActive: true when TAA or FSR is resolving (uses 1-tap IGN-dithered cascade blend).
    void Bind(Rhi::Device& device, Rhi::Bindings& bindings, bool temporalActive = false);

    // The first cascade's, for LightCB.
    DirectX::XMMATRIX GetLightViewProj() const { return m_cascadeVP[0]; }

    // Accessors for post-process passes (e.g. volumetric fog) that need to sample
    // the sun shadow outside the lit pass.
    // The cascades in State::ShaderRead; empty (fully lit) if they were never rendered.
    Rhi::TextureView          ReadCascades(Rhi::CommandList& commands);
    const Rhi::SamplerPtr&    GetShadowSampler() const { return m_shadowSampler; }
    DirectX::XMMATRIX         GetCascadeVP(int i) const { return m_cascadeVP[i]; }
    float                     GetSplitFar(int i) const { return m_splits[i + 1]; }
    float                     GetTexelWorld(int i) const { return m_texelWorld[i]; }

    // Public tuning parameters
    float splitLambda = 0.88f; // PSSM lambda (0=linear, 1=logarithmic)

private:
    struct ShadowCBData
    {
        DirectX::XMFLOAT4X4 viewProj;
    };

    // Mirrors ShadowCacheResolveCB in ShadowCacheResolve.hlsl.
    struct ResolveCBData
    {
        uint32_t origin[2];
        uint32_t resolution;
        uint32_t slice;
        float    depthScale;
        float    depthOffset;
        float    pad[2];
    };

    // Window of light-space texels: u grows with light x, v against light y.
    struct Window
    {
        int32_t u = 0, v = 0;
    };

    // Static depth of one cascade and the light it is drawn for.
    struct StaticCache
    {
        bool                valid = false;    // depth matches `drawn`
        bool                resolved = false; // the cascade map holds it, without moving casters
        float               radius = 0.0f;    // half the cascade's world size
        float               fit = 0.0f;       // radius the camera asked for last frame
        int                 steadyFrames = 0; // frames `fit` has not changed
        DirectX::XMFLOAT3   toLight = {};
        DirectX::XMFLOAT4X4 basis = {};       // world -> light space
        uint64_t            casterHash = 0;
        float               minZ = 0.0f, maxZ = 1.0f; // light-space depth range of the level
        Window              drawn;
        Window              wanted;
        float               mapMinZ = 0.0f, mapMaxZ = 1.0f; // of the cascade map this frame
        Window              resolvedWindow;
        float               resolvedMinZ = 0.0f;

        bool IsMapCurrent() const
        {
            return resolved && resolvedMinZ == mapMinZ &&
                   resolvedWindow.u == wanted.u && resolvedWindow.v == wanted.v;
        }
    };

    void     FollowLight(DirectX::FXMVECTOR toLight);
    void     FitRadius(int cascade, float sphereRadius);

    uint32_t UpdateStaticCache(Rhi::Device& device, ShadowBatcher& batcher, const ShadowCasterList& casters, int cascade);
    uint32_t RedrawCache(Rhi::Device& device, ShadowBatcher& batcher, const ShadowCasterList& casters, int cascade);
    uint32_t ScrollCache(Rhi::Device& device, ShadowBatcher& batcher, const ShadowCasterList& casters, int cascade);
    // Inside a pass on the cascade's cache layer.
    uint32_t DrawCacheRect(Rhi::Device& device, ShadowBatcher& batcher, const ShadowCasterList& casters,
                           int cascade, int32_t u0, int32_t v0, int32_t u1, int32_t v1);
    void     ResolveCache(Rhi::Device& device, int cascade);

    struct CSMCBData
    {
        DirectX::XMFLOAT4X4 cascadeVP[CSM_NUM_CASCADES];
        float splitDistances[4]; // view-space far Z per cascade
        float texelSizes[4];     // world-space texel size per cascade
        float depthScales[4];    // 1 / ortho Z range per cascade (for Z-normalized bias)
        float csmInfo[4];        // x=invRes, y=fadeStart, z=fadeEnd, w=ditherBlend
    };
    static_assert(sizeof(CSMCBData) == 320, "CSMCBData must match Basic.hlsl CSMCB");

    uint32_t m_resolution = 2048;
    static constexpr uint32_t k_probeResolution = 512;
    bool     m_orthographic = false;
    bool     m_probeMode = false;

    DirectX::XMMATRIX m_cascadeVP[CSM_NUM_CASCADES] = {};
    float             m_splits[CSM_NUM_CASCADES + 1] = {};
    float             m_texelWorld[CSM_NUM_CASCADES] = {};
    float             m_depthScale[CSM_NUM_CASCADES] = {};
    DirectX::XMMATRIX m_probeVP = DirectX::XMMatrixIdentity();
    float             m_probeTexelWorld = 0.1f;
    float             m_probeDepthScale = 0.01f;
    float             m_probeFar = 120.0f;
    StaticCache       m_cache[CSM_NUM_CASCADES];

    struct DepthArray
    {
        Rhi::TexturePtr texture;
        Rhi::State      state = Rhi::State::Undefined;
        // Every layer, for shaders.
        Rhi::TextureView View() const;
    };
    bool CreateDepth(Rhi::Device& device, DepthArray& depth, Rhi::Format format, uint32_t size, uint32_t layers,
                     const char* name);
    // Nothing when the texture is in `state` already.
    static void Transition(Rhi::CommandList& commands, DepthArray& depth, Rhi::State state);
    static void BeginLayer(Rhi::CommandList& commands, const DepthArray& depth, uint32_t layer, Rhi::LoadOp load);
    // Inside a depth pass.
    uint32_t DrawCasters(Rhi::Device& device, ShadowBatcher& batcher, const ShadowCasterList& casters,
                         const ShadowPipelines& pipelines, DirectX::FXMMATRIX viewProj, const DirectX::XMFLOAT3& toLight,
                         float minCasterSize, ShadowCasterSet set);

    DepthArray      m_cascades; // D16, one layer per cascade
    // The static caches. D32: their depth range is the whole level's, so they survive camera movement along the light.
    DepthArray      m_cacheDepth;
    DepthArray      m_probe;    // D16, one layer
    Rhi::SamplerPtr m_shadowSampler;
    ShadowPipelines m_pipelines;
    ShadowPipelines m_cachePipelines;
    Rhi::PipelinePtr m_clearPipeline;   // clears the viewport's part of a cache
    Rhi::PipelinePtr m_resolvePipeline; // cache -> cascade
};

} // namespace SE
