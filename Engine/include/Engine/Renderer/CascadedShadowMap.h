#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <cstdint>
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/ShaderLibrary.h"
#include "Engine/Renderer/Frustum.h"
#include "Engine/Renderer/ShadowBatcher.h"
#include "Engine/Renderer/ShadowMaterial.h"
namespace SE {

static constexpr int CSM_NUM_CASCADES = 4;

class CascadedShadowMap
{
public:
    bool Init(Rhi::Device& device, ShaderLibrary& shaders, uint32_t resolution = 2048);

    // Compute cascade split distances and per-cascade light view-projection matrices.
    void Update(DirectX::XMFLOAT3 lightDir,
                DirectX::XMMATRIX cameraView,
                DirectX::XMMATRIX cameraProj,
                float cameraNear, float cameraFar);

    // Render shadow depth for a single cascade.
    void BeginCascade(ID3D11DeviceContext* ctx, int cascade);
    // Culls and draws all shadow casters (instanced opaque depth-only, then cutout/billboard).
    uint32_t DrawCasters(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                         const ShadowCasterList& casters);
    void EndCascade(ID3D11DeviceContext* ctx);

    // Lightweight single-cascade 512x512 sun shadow pass for reflection probe captures
    // (64x fewer pixels than 4x2048^2). Next main Update() leaves probe mode automatically.
    uint32_t RenderProbeShadow(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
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
    ID3D11ShaderResourceView* GetShadowSRV() const { return m_srv.Get(); }
    ID3D11SamplerState*       GetShadowSampler() const { return m_shadowSampler.Get(); }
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
    int      m_currentCascade = 0;
    bool     m_orthographic = false;
    bool     m_probeMode = false;
    Frustum  m_cascadeFrustum; // of m_cascadeVP[m_currentCascade]

    DirectX::XMMATRIX m_cascadeVP[CSM_NUM_CASCADES] = {};
    float             m_splits[CSM_NUM_CASCADES + 1] = {};
    float             m_texelWorld[CSM_NUM_CASCADES] = {};
    float             m_depthScale[CSM_NUM_CASCADES] = {};
    DirectX::XMMATRIX m_probeVP = DirectX::XMMatrixIdentity();
    float             m_probeTexelWorld = 0.1f;
    float             m_probeDepthScale = 0.01f;
    float             m_probeFar = 120.0f;
    DirectX::XMFLOAT3 m_toLight = { 0.0f, 1.0f, 0.0f }; // normalised Update lightDir (toward the sun)

    Microsoft::WRL::ComPtr<ID3D11Texture2D>           m_depthTex;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView>    m_dsv[CSM_NUM_CASCADES];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>  m_srv;
    Microsoft::WRL::ComPtr<ID3D11Texture2D>           m_probeDepthTex;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView>    m_probeDSV;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>  m_probeSRV;
    Microsoft::WRL::ComPtr<ID3D11SamplerState>        m_shadowSampler;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState>     m_shadowRS;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState>     m_cutoutRS;

    const ShaderPermutation* m_opaquePerm = nullptr;
    const ShaderPermutation* m_cutoutPerm = nullptr;
    ConstantBuffer<ShadowCBData> m_cb;
    ConstantBuffer<CSMCBData>    m_csmCB;
    D3D11_VIEWPORT          m_savedVP  = {};
    ID3D11RenderTargetView* m_savedRTV = nullptr;
    ID3D11DepthStencilView* m_savedDSV = nullptr;
    ID3D11RasterizerState*  m_savedRS  = nullptr;
};

} // namespace SE
