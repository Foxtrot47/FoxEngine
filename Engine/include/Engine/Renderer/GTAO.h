#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

// Ground Truth Ambient Occlusion (Jimenez et al. 2016), after Intel XeGTAO, computed from the
// prepass for the lit pass to apply to ambient light.
//
// Depth is linearised into a 5-level view-Z chain; each pixel then searches the horizon
// along `slices` screen directions (`steps` per side) and integrates the visible
// cosine-weighted arc analytically. The search noise rotates every frame and is averaged
// by a reprojected history (velocity buffer, depth rejection, neighbourhood clip), then
// cleaned by an edge-aware filter.
class GTAO
{
public:
    bool Init(Rhi::Device& device, uint32_t width, uint32_t height);
    bool Resize(Rhi::Device& device, uint32_t width, uint32_t height);

    // The visibility (1 = open) of each pixel, from the depth of `scene` and its normals. `frameIndex` must
    // advance by one per rendered frame: it rotates the sampling noise, and a gap drops
    // the history. `velocity` is the jitter-free UV-space motion buffer (current -
    // previous); `view` and the (jittered) `proj` are this frame's, kept for the next call
    // to align its history.
    const Rhi::TexturePtr& Compute(Rhi::Device& device, RenderTarget& scene, RenderTarget& normal, RenderTarget& velocity,
                                   DirectX::XMMATRIX view, DirectX::XMMATRIX proj, uint32_t frameIndex);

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
        float mipOffset, maxScreenRadius, bounceAlbedo, pad;
        int32_t  sliceCount, stepCount;
        uint32_t noiseIndex;
        int32_t  applyFilter;
        float    temporalFrames;
        int32_t  historyValid;
        float    jitterDeltaU, jitterDeltaV;
        DirectX::XMFLOAT4X4 currToPrevView;
    };
    static_assert(sizeof(GTAOCBData) == 176, "GTAOCBData must match the GTAOCB cbuffer");

    // View-space Z chain: mip 0 is full resolution, each level halves it. Rewritten every frame.
    Rhi::TexturePtr m_viewZ;

    RenderTarget m_aoA;  // linear visibility (unclamped), then denoise ping-pong
    RenderTarget m_aoB;
    // (visibility, view z, sample count): last frame's and this frame's accumulation.
    RenderTarget m_history[2];
    uint32_t     m_historyIdx   = 0;
    bool         m_historyValid = false;
    uint32_t     m_lastFrame    = 0;
    DirectX::XMFLOAT4X4 m_prevView = {};
    DirectX::XMFLOAT2   m_prevJitter = {};  // projection jitter of the last frame, NDC

    Rhi::PipelinePtr m_linearize;
    Rhi::PipelinePtr m_downsample;
    Rhi::PipelinePtr m_main;
    Rhi::PipelinePtr m_denoise;
    Rhi::PipelinePtr m_finish;
    Rhi::PipelinePtr m_temporal;
    Rhi::SamplerPtr  m_pointSampler;
};

} // namespace SE
