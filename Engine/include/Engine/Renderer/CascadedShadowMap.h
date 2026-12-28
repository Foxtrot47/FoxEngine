#pragma once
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

// The level's own meshes are cached per cascade, addressed by world texel modulo the map size:
// camera movement draws only the strips it exposes, and each frame copies the cache into the
// cascade and draws the moving casters on top. The cached light direction follows the sun in
// small steps, one cascade per frame.
class CascadedShadowMap
{
public:
    bool Init(ID3D11Device* device, ShaderLibrary& shaders, uint32_t resolution = 2048);

    // Compute cascade split distances and per-cascade light view-projection matrices.
    void Update(DirectX::XMFLOAT3 lightDir,
                DirectX::XMMATRIX cameraView,
                DirectX::XMMATRIX cameraProj,
                float cameraNear, float cameraFar);

    // Drops the cached static depth, for casters replaced behind the same addresses.
    void InvalidateCache()
    {
        for (StaticCache& cache : m_cache)
            cache.valid = false;
    }

    // Brings the four cascades up to date; returns the caster draw calls issued.
    uint32_t Render(ID3D11DeviceContext* ctx, ShadowBatcher& batcher, const ShadowCasterList& casters);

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

    uint32_t UpdateStaticCache(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                               const ShadowCasterList& casters, int cascade);
    uint32_t RedrawCache(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                         const ShadowCasterList& casters, int cascade);
    uint32_t ScrollCache(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                         const ShadowCasterList& casters, int cascade);
    uint32_t DrawCacheRect(ID3D11DeviceContext* ctx, ShadowBatcher& batcher, const ShadowCasterList& casters,
                           int cascade, int32_t u0, int32_t v0, int32_t u1, int32_t v1);
    void     ResolveCache(ID3D11DeviceContext* ctx, int cascade);
    void     DrawFullscreen(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps);
    uint32_t DrawCasters(ID3D11DeviceContext* ctx, ShadowBatcher& batcher, const ShadowCasterList& casters,
                         int cascade, DirectX::FXMMATRIX viewProj, ShadowCasterSet set);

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
    StaticCache m_cache[CSM_NUM_CASCADES];

    DirectX::XMMATRIX m_cascadeVP[CSM_NUM_CASCADES] = {};
    float             m_splits[CSM_NUM_CASCADES + 1] = {};
    float             m_texelWorld[CSM_NUM_CASCADES] = {};
    float             m_depthScale[CSM_NUM_CASCADES] = {};
    DirectX::XMMATRIX m_probeVP = DirectX::XMMatrixIdentity();
    float             m_probeTexelWorld = 0.1f;
    float             m_probeDepthScale = 0.01f;
    float             m_probeFar = 120.0f;

    Microsoft::WRL::ComPtr<ID3D11Texture2D>           m_depthTex;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView>    m_dsv[CSM_NUM_CASCADES];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>  m_srv;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView>    m_cacheDSV[CSM_NUM_CASCADES];
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>  m_cacheSRV;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState>   m_overwriteDSS;
    Microsoft::WRL::ComPtr<ID3D11Texture2D>           m_probeDepthTex;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView>    m_probeDSV;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>  m_probeSRV;
    Microsoft::WRL::ComPtr<ID3D11SamplerState>        m_shadowSampler;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState>     m_shadowRS;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState>     m_cutoutRS;

    const ShaderPermutation* m_opaquePerm = nullptr;
    const ShaderPermutation* m_cutoutPerm = nullptr;
    const ShaderPermutation* m_resolvePerm = nullptr;
    ConstantBuffer<ShadowCBData>  m_cb;
    ConstantBuffer<ResolveCBData> m_resolveCB;
    ConstantBuffer<CSMCBData>     m_csmCB;
};

} // namespace SE
