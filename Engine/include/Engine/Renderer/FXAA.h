#pragma once
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

class FXAA
{
public:
    bool Init(Rhi::Device& device);

    // Filters the tone-mapped image into `target` (display format, State::RenderTarget).
    void Apply(Rhi::Device& device, RenderTarget& ldr, const Rhi::TextureView& target);

    bool  enabled         = true;
    float subpixQuality   = 0.75f;
    float edgeThreshold   = 0.166f;
    float edgeThresholdMin = 0.0833f;

private:
    struct CBData
    {
        float rcpFrameX;
        float rcpFrameY;
        float subpixQuality;
        float edgeThreshold;
        float edgeThresholdMin;
        float _pad[3];
    };

    Rhi::PipelinePtr m_pipeline;
    Rhi::SamplerPtr  m_sampler;
};

} // namespace SE
