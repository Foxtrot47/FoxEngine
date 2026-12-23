#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <cstdint>
#include "Engine/Renderer/ShaderLibrary.h"
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/FullscreenQuad.h"
#include "Engine/Renderer/RenderTarget.h"

using Microsoft::WRL::ComPtr;

namespace SE {

// Ground Truth Ambient Occlusion (Jimenez et al. 2016) post-process, after Intel XeGTAO.
// Call Apply() after the forward pass, before fog and temporal AA.
//
// Depth is linearised into a 5-level view-Z chain; each pixel then searches the horizon
// along `slices` screen directions (`steps` per side) and integrates the visible
// cosine-weighted arc analytically. The search noise rotates every frame and is averaged
// by a reprojected history (velocity buffer, depth rejection, neighbourhood clip), then
// cleaned by an edge-aware filter and multiplied into the HDR scene. The forward pass has
// no ambient-only buffer, so the
// product is weighted by the pixel's direct-sun fraction (normal RT alpha): see
// `directLightAO`.
class GTAO
{
public:
    bool Init(Rhi::Device& device, ShaderLibrary& shaders,
              uint32_t width, uint32_t height);
    void Resize(Rhi::Device& device, uint32_t width, uint32_t height);
    void Shutdown();

    // Computes AO from depth + normals and multiplies it into hdrRT. `frameIndex` must
    // advance by one per rendered frame: it rotates the sampling noise, and a gap drops
    // the history. `velocitySRV` is the jitter-free UV-space motion buffer (current -
    // previous); `view` and the (jittered) `proj` are this frame's, kept for the next call
    // to align its history.
    void Apply(ID3D11DeviceContext* ctx,
               RenderTarget& hdrRT,
               ID3D11ShaderResourceView* depthSRV,
               ID3D11ShaderResourceView* normalSRV,
               ID3D11ShaderResourceView* velocitySRV,
               DirectX::XMMATRIX view,
               DirectX::XMMATRIX proj,
               uint32_t frameIndex);

    // Camera cut or scene change: the next frame starts from the raw samples.
    void ResetHistory() { m_historyValid = false; }

    float radius  = 0.75f;  // world-space search radius, metres
    float falloff = 0.6f;   // fraction of the radius over which occluders fade out
    float power   = 1.5f;   // contrast: visibility^power
    int   slices  = 2;      // screen-space directions per pixel (1..4)
    int   steps   = 4;      // horizon samples per side of a slice (2..8)
    float thinOccluder = 0.0f; // 0..0.7: let the eye see past thin occluders
    int   temporalFrames = 24; // 1..32: history length of the temporal accumulation, 1 = off
    int   denoisePasses = 1;   // 0..3 passes of the 3x3 edge-aware filter
    float directLightAO = 0.5f;  // 0..1: share of AO kept where the sun lights the pixel
    float bounceAlbedo  = 0.4f;  // multi-bounce albedo assumed for every surface, 0 = off

private:
    static constexpr uint32_t k_depthMips = 5;

    struct alignas(16) GTAOCBData
    {
        DirectX::XMFLOAT4 ndcToView;
        float viewportW, viewportH;
        float pixelW, pixelH;
        float projC, projD, skyZ, effectRadius;
        float falloffRange, finalPower, thinOccluder, sampleDistPower;
        float mipOffset, maxScreenRadius, bounceAlbedo, directLightAO;
        int32_t  sliceCount, stepCount;
        uint32_t noiseIndex;
        int32_t  applyFilter;
        float    temporalFrames;
        int32_t  historyValid;
        float    jitterDeltaU, jitterDeltaV;
        DirectX::XMFLOAT4X4 currToPrevView;
    };
    static_assert(sizeof(GTAOCBData) == 176, "GTAOCBData must match the GTAOCB cbuffer");

    bool CreateTargets(Rhi::Device& device, uint32_t width, uint32_t height);
    void ReleaseTargets();

    void DrawPass(ID3D11DeviceContext* ctx, const ShaderPermutation* perm,
                  uint32_t width, uint32_t height);

    // View-space Z chain: mip 0 is full resolution, each level halves it.
    ComPtr<ID3D11Texture2D>          m_viewZ;
    ComPtr<ID3D11ShaderResourceView> m_viewZAll;
    ComPtr<ID3D11ShaderResourceView> m_viewZMipSRV[k_depthMips];
    ComPtr<ID3D11RenderTargetView>   m_viewZMipRTV[k_depthMips];
    uint32_t                         m_mipCount = 0;

    RenderTarget m_aoA;  // linear visibility (unclamped), then denoise ping-pong
    RenderTarget m_aoB;
    // (visibility, view z, sample count): last frame's and this frame's accumulation.
    RenderTarget m_history[2];
    uint32_t     m_historyIdx   = 0;
    bool         m_historyValid = false;
    uint32_t     m_lastFrame    = 0;
    DirectX::XMFLOAT4X4 m_prevView = {};
    DirectX::XMFLOAT2   m_prevJitter = {};  // projection jitter of the last frame, NDC

    const ShaderPermutation* m_linearizePerm = nullptr;
    const ShaderPermutation* m_downsamplePerm = nullptr;
    const ShaderPermutation* m_mainPerm      = nullptr;
    const ShaderPermutation* m_denoisePerm   = nullptr;
    const ShaderPermutation* m_applyPerm     = nullptr;
    const ShaderPermutation* m_temporalPerm  = nullptr;

    ConstantBuffer<GTAOCBData> m_cb;
    FullscreenQuad             m_quad;
    ComPtr<ID3D11SamplerState> m_pointSampler;
    ComPtr<ID3D11BlendState>   m_multiplyBlend;
    uint32_t                   m_width  = 0;
    uint32_t                   m_height = 0;
};

} // namespace SE
