#pragma once
#include "Engine/Renderer/PrepassRays.h"

namespace SE {

// Ambient occlusion by rays (RTAO.hlsl): sees what is off screen or hidden, which GTAO cannot. One
// ray per pixel, cleaned up by the Denoiser.
class RTAO
{
public:
    // Stays unsupported without ray tracing or a denoiser, or when something fails (logged).
    void Init(Rhi::Device& device, uint32_t width, uint32_t height);
    void Resize(uint32_t width, uint32_t height);
    bool IsSupported() const { return m_supported; }
    void Release(); // while off

    // The visibility (1 = open) of each pixel; null when it failed.
    Rhi::TexturePtr Compute(Rhi::Device& device, const PrepassRays::Frame& frame);

    // Camera cut or scene change: the next frame starts without history.
    void ResetHistory() { m_rays.ResetHistory(); }

    float radius       = 2.0f; // metres; occlusion fades out linearly up to here
    float power        = 1.0f; // contrast: visibility^power
    int   samples      = 1;    // rays per pixel
    float bounceAlbedo = 0.4f; // multi-bounce albedo assumed for every surface, 0 = off
    bool  halfRate     = true; // PrepassRays::Settings::halfRate
    bool  denoise      = true; // off, with many samples: the reference for judging the denoised result

private:
    bool             m_supported = false;
    PrepassRays      m_rays;
    Rhi::PipelinePtr m_finish;
    Rhi::TexturePtr  m_visibility;
};

} // namespace SE
