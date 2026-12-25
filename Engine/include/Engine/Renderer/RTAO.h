#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/Denoiser.h"
#include "Engine/Renderer/RayScene.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

// Ambient occlusion by rays (RTAO.hlsl): sees what is off screen or hidden, which GTAO cannot. One
// ray per pixel, cleaned up by the Denoiser.
class RTAO
{
public:
    // Stays unsupported without ray tracing or a denoiser, or when something fails (logged).
    void Init(Rhi::Device& device, uint32_t width, uint32_t height);
    void Resize(Rhi::Device& device, uint32_t width, uint32_t height);
    bool IsSupported() const { return m_supported; }

    // The visibility (1 = open) of each pixel, from the depth of `scene`, its normals and the built
    // `rays`; null when it failed. `frameIndex` advances by one per rendered frame, a gap drops the
    // history. `velocity`: uv-space, current - previous, without jitter.
    Rhi::TexturePtr Compute(Rhi::Device& device, RenderTarget& scene, RenderTarget& normal, RenderTarget& velocity,
                            const RayScene& rays, DirectX::FXMMATRIX view, DirectX::CXMMATRIX proj,
                            DirectX::CXMMATRIX projNoJitter, uint32_t frameIndex, float deltaTime);

    // Camera cut or scene change: the next frame starts without history.
    void ResetHistory() { m_denoiser.ResetHistory(); }

    float radius       = 2.0f; // metres; occlusion fades out linearly up to here
    float power        = 1.0f; // contrast: visibility^power
    int   samples      = 1;    // rays per pixel
    float bounceAlbedo = 0.4f; // multi-bounce albedo assumed for every surface, 0 = off
    bool  denoise      = true; // off, with many samples: the reference for judging the denoised result

private:
    struct alignas(16) Constants
    {
        DirectX::XMFLOAT4X4 invView;
        DirectX::XMFLOAT4   ndcToView;
        float    width, height, projC, projD;
        float    radius, power, bounceAlbedo, skyZ;
        uint32_t samples, noiseIndex;
        float    pixelSpread, pad;
    };

    bool             m_supported = false;
    Rhi::PipelinePtr m_trace, m_finish;
    Rhi::TexturePtr  m_viewZ, m_normal, m_raw, m_visibility;
    Denoiser         m_denoiser;
};

} // namespace SE
