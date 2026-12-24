#pragma once
#include <cstdint>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

// Dual Kawase bloom: threshold → 5-level Kawase downsample → Kawase upsample → additive composite.
// Call Apply() between the final HDR scene draw and tone mapping.
class Bloom
{
public:
    static constexpr int k_numLevels = 5;

    bool Init(Rhi::Device& device, uint32_t width, uint32_t height);
    bool Resize(Rhi::Device& device, uint32_t width, uint32_t height);

    // Reads from hdrRT, additively blends the bloom result back into it.
    void Apply(Rhi::Device& device, RenderTarget& hdrRT);

    bool  enabled   = true;
    float threshold = 0.8f;    // HDR luminance at which bloom begins
    float intensity = 0.04f;   // additive scale of the final bloom contribution
    float scatter   = 0.7f;    // blend weight across upsample levels (0=sharp, 1=spread)

private:
    struct BloomCB
    {
        float texelSizeX, texelSizeY;  // 1 / source dimensions
        float threshold;
        float intensity;
        float scatter;
        float _pad[3];
    };

    // The constants of a pass that reads `source`.
    BloomCB Constants(const RenderTarget& source, float scatterWeight = 0.0f) const;

    RenderTarget m_downChain[k_numLevels];
    RenderTarget m_upChain[k_numLevels - 1];

    Rhi::PipelinePtr m_threshold;
    Rhi::PipelinePtr m_downsample;
    Rhi::PipelinePtr m_upsample;
    Rhi::PipelinePtr m_composite;
    Rhi::SamplerPtr  m_linearSampler;
};

} // namespace SE
