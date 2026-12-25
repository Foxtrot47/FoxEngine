#pragma once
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
        Resize(device, width, height);
    }
    void Resize(Rhi::Device& device, uint32_t width, uint32_t height) { m_supported = m_ready && m_rays.Resize(device, width, height); }
    bool IsSupported() const { return m_supported; }
    void ResetHistory() { m_rays.ResetHistory(); }

    // Pre-exposed YCoCg radiance; null when it failed. `lighting`: what Basic.hlsl reads per pass.
    Rhi::TexturePtr Compute(Rhi::Device& device, const PrepassRays::Frame& frame, const Rhi::Bindings& lighting)
    {
        PrepassRays::Settings settings;
        settings.params  = { maxRoughness, 0.0f, 0.0f, 0.0f };
        settings.samples = samples;
        settings.denoise = denoise;
        settings.halfRate = halfRate;
        Rhi::TexturePtr reflections = m_rays.Trace(device, frame, settings, lighting);
        m_supported = reflections != nullptr;
        return reflections;
    }
    const Rhi::TexturePtr& ViewZ() const { return m_rays.ViewZ(); }

    float    maxRoughness = 0.5f; // rougher surfaces keep the probes
    uint32_t samples      = 1;    // rays per pixel; many without `denoise` make the reference
    bool     halfRate     = true; // PrepassRays::Settings::halfRate
    bool     denoise      = true;

private:
    bool        m_ready = false, m_supported = false;
    PrepassRays m_rays;
};

} // namespace SE
