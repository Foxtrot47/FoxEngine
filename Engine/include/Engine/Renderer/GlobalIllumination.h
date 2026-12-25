#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RayScene.h"

namespace SE {

// Indirect diffuse light from light probes that rays keep up to date (DDGI): nested grids around the camera,
// one of them updated per frame. Everything that reads Environment.hlsli's DiffuseIBL uses them; outside the
// grids the irradiance maps take over.
class GlobalIllumination
{
public:
    static constexpr int k_cascades = 4; // GlobalIllumination.hlsli GI_CASCADES
    float spacing = 1.0f; // metres between the probes of the finest grid; each further one doubles it

    // Stays unsupported without ray tracing, or when something fails (logged).
    void Init(Rhi::Device& device);
    bool IsSupported() const { return m_supported; }
    // Scene change: every probe starts over, and all grids update at once for a few frames.
    void Reset();

    // Between render passes, after `rays` was built. `lighting`: what Basic.hlsl reads per pass, with Bind's.
    void Update(Rhi::Device& device, const RayScene& rays, const Rhi::Bindings& lighting, DirectX::XMFLOAT3 eye, float preExposure);
    // b10, t17-t19; nothing before the first Update.
    void Bind(Rhi::Device& device, Rhi::Bindings& bindings) const;

private:
    struct alignas(16) SampleConstants // GlobalIlluminationCB
    {
        int32_t base[k_cascades][4];
        float   spacing[4];
        float   decode[4];
        int32_t enabled, pad[3];
    };
    struct Tracked
    {
        Rhi::TexturePtr texture;
        Rhi::State      state = Rhi::State::Undefined;
    };
    void UpdateCascade(Rhi::Device& device, const RayScene& rays, const Rhi::Bindings& lighting, int cascade,
                       DirectX::XMFLOAT3 eye, float preExposure);

    bool             m_supported = false;
    Rhi::PipelinePtr m_passes[5]; // GI_PASS
    Tracked          m_irradiance, m_depth, m_probes, m_rays;
    SampleConstants  m_constants = {};
    float            m_builtSpacing = 0.0f;
    uint32_t         m_updates = 0; // since Reset
};

} // namespace SE
