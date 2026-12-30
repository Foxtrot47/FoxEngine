#pragma once
#include <cmath>
#include "Engine/Renderer/PrepassRays.h"

namespace SE {

// What smooth surfaces reflect, by one denoised ray per pixel (RayReflections.hlsl). The lit pass uses it in
// place of the reflection probes, the global map and the planar reflector.
class RayReflections
{
public:
    // Stays unsupported without ray tracing or a denoiser, or when something fails (logged).
    void Init(Rhi::Device& device, uint32_t width, uint32_t height)
    {
        m_ready = m_rays.Init(device, { "Engine/Shaders/RayReflections.hlsl", "CS_Main", {}, nullptr },
                              Denoiser::Signal::Reflections, "reflections");
        Resize(width, height);
    }
    void Resize(uint32_t width, uint32_t height)
    {
        m_rays.Resize(width, height);
        m_supported = m_ready;
    }
    bool IsSupported() const { return m_supported; }
    void Release() { m_rays.Release(); } // while off
    void ResetHistory()
    {
        m_rays.ResetHistory();
        m_exposure = 0.0f;
    }

    // YCoCg radiance times Exposure(); null when it failed. `lighting`: what Basic.hlsl reads per pass.
    Rhi::TexturePtr Compute(Rhi::Device& device, const PrepassRays::Frame& frame, const Rhi::Bindings& lighting, float preExposure)
    {
        // The denoiser cannot rescale its history, so its input keeps one exposure while the frame's adapts. Half
        // floats have room for this many stops of drift; beyond them the history starts again.
        constexpr float k_maxDrift = 5.0f;
        if (m_exposure <= 0.0f || std::fabs(std::log2(preExposure / m_exposure)) > k_maxDrift)
        {
            m_rays.ResetHistory();
            m_exposure = preExposure;
        }
        PrepassRays::Settings settings;
        settings.params  = { maxRoughness, m_exposure / preExposure, 0.0f, 0.0f };
        settings.samples = samples;
        settings.denoise = denoise;
        settings.halfRate = halfRate;
        Rhi::TexturePtr reflections = m_rays.Trace(device, frame, settings, lighting);
        m_supported = reflections != nullptr;
        return reflections;
    }
    const Rhi::TexturePtr& ViewZ() const { return m_rays.ViewZ(); }
    float Exposure() const { return m_exposure; } // of the last Compute

    float    maxRoughness = 0.5f; // rougher surfaces keep the probes
    uint32_t samples      = 1;    // rays per pixel; many without `denoise` make the reference
    bool     halfRate     = true; // PrepassRays::Settings::halfRate
    bool     denoise      = true;

private:
    bool        m_ready = false, m_supported = false;
    float       m_exposure = 0.0f; // 0: takes the next frame's
    PrepassRays m_rays;
};

} // namespace SE
