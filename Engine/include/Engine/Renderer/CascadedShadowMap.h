#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <cstdint>
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/Frustum.h"
#include "Engine/Renderer/ShadowBatcher.h"
#include "Engine/Renderer/ShadowMaterial.h"
namespace SE {

static constexpr int CSM_NUM_CASCADES = 4;

class CascadedShadowMap
{
public:
    bool Init(Rhi::Device& device, uint32_t resolution = 2048);

    // Compute cascade split distances and per-cascade light view-projection matrices.
    void Update(DirectX::XMFLOAT3 lightDir,
                DirectX::XMMATRIX cameraView,
                DirectX::XMMATRIX cameraProj,
                float cameraNear, float cameraFar);

    // Culls and draws the casters into every cascade; outside render passes. Returns the
    // number of draws.
    uint32_t Render(Rhi::Device& device, ShadowBatcher& batcher, const ShadowCasterList& casters);

    // Lightweight single-cascade 512x512 sun shadow pass for reflection probe captures
    // (64x fewer pixels than 4x2048^2). Next main Update() leaves probe mode automatically.
    uint32_t RenderProbeShadow(Rhi::Device& device, ShadowBatcher& batcher,
                               const ShadowCasterList& casters,
                               DirectX::XMFLOAT3 lightDir,
                               DirectX::XMMATRIX probeView, DirectX::XMMATRIX probeProj,
                               float nearZ, float maxRange);

    // Bind cascade array SRV (t3), sampler (s1), and CSM cbuffer (b6) for lit pass.
    // temporalActive: true when TAA or FSR is resolving (uses 1-tap IGN-dithered cascade blend).
    void BindForLitPass(ID3D11DeviceContext* ctx, bool temporalActive = false);
    void Unbind(ID3D11DeviceContext* ctx);

    // For backwards compat with LightCB (uses cascade 0 as primary)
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
    DirectX::XMFLOAT3 m_toLight = { 0.0f, 1.0f, 0.0f }; // normalised Update lightDir (toward the sun)

    struct DepthArray
    {
        Rhi::TexturePtr           texture;
        Rhi::State                state = Rhi::State::Undefined;
        ID3D11ShaderResourceView* srv = nullptr; // kept by the texture
    };
    bool CreateDepth(Rhi::Device& device, DepthArray& depth, uint32_t size, uint32_t layers, const char* name);
    static void Transition(Rhi::CommandList& commands, DepthArray& depth, Rhi::State state);
    // Clears one layer and draws the casters into it.
    uint32_t RenderLayer(Rhi::Device& device, const DepthArray& depth, uint32_t layer,
                         ShadowBatcher& batcher, const ShadowCasterList& casters,
                         DirectX::FXMMATRIX viewProj, float minCasterSize);

    DepthArray      m_cascades; // D16, one layer per cascade
    DepthArray      m_probe;    // D16, one layer
    Rhi::SamplerPtr m_shadowSampler;
    ShadowPipelines m_pipelines;
    ConstantBuffer<CSMCBData> m_csmCB;
};

} // namespace SE
