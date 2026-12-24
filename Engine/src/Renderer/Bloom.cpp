#include "Engine/Renderer/Bloom.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/Fullscreen.h"
#include <algorithm>

namespace SE {

bool Bloom::Init(Rhi::Device& device, uint32_t width, uint32_t height)
{
    const char* shader = "Engine/Shaders/Bloom.hlsl";
    constexpr Rhi::Format format = Rhi::Format::RGBA16_Float;
    Rhi::BlendState additive;
    additive.enable   = true;
    additive.dstColor = additive.dstAlpha = Rhi::BlendFactor::One;
    m_threshold  = CreateFullscreenPipeline(device, shader, { { "BLOOM_THRESHOLD", "1" } }, format);
    m_downsample = CreateFullscreenPipeline(device, shader, { { "BLOOM_DOWNSAMPLE", "1" } }, format);
    m_upsample   = CreateFullscreenPipeline(device, shader, { { "BLOOM_UPSAMPLE", "1" } }, format);
    m_composite  = CreateFullscreenPipeline(device, shader, { { "BLOOM_COMPOSITE", "1" } }, format, additive);
    m_linearSampler = device.CreateSampler({ Rhi::Filter::Linear, Rhi::Filter::Linear, Rhi::AddressMode::Clamp,
                                             Rhi::AddressMode::Clamp });
    if (!m_threshold || !m_downsample || !m_upsample || !m_composite || !m_linearSampler ||
        !Resize(device, width, height))
        return false;
    SE_LOG_INFO("Bloom initialised — %d levels, %ux%u base", k_numLevels, width / 2, height / 2);
    return true;
}

bool Bloom::Resize(Rhi::Device& device, uint32_t width, uint32_t height)
{
    bool ok = true;
    for (int k = 0; k < k_numLevels; ++k)
    {
        const uint32_t w = (std::max)(1u, width >> (k + 1));
        const uint32_t h = (std::max)(1u, height >> (k + 1));
        ok = m_downChain[k].Init(device, w, h, Rhi::Format::RGBA16_Float) && ok;
        if (k < k_numLevels - 1)
            ok = m_upChain[k].Init(device, w, h, Rhi::Format::RGBA16_Float) && ok;
    }
    return ok;
}

Bloom::BloomCB Bloom::Constants(const RenderTarget& source, float scatterWeight) const
{
    BloomCB cb = {};
    cb.texelSizeX = 1.0f / static_cast<float>(source.GetWidth());
    cb.texelSizeY = 1.0f / static_cast<float>(source.GetHeight());
    cb.threshold  = threshold;
    cb.intensity  = intensity;
    cb.scatter    = scatterWeight;
    return cb;
}

void Bloom::Apply(Rhi::Device& device, RenderTarget& hdrRT)
{
    if (!enabled)
        return;
    Rhi::CommandList& commands = device.Commands();
    const auto draw = [&](const Rhi::PipelinePtr& pipeline, RenderTarget& target, RenderTarget& source,
                          RenderTarget* addend = nullptr, Rhi::LoadOp load = Rhi::LoadOp::Discard) {
        Rhi::Bindings bindings;
        bindings.Constants(0, device.Constants(Constants(source, addend ? scatter : 0.0f))).Sampler(0, m_linearSampler);
        source.To(commands, Rhi::State::ShaderRead);
        bindings.Texture(0, source.GetTexture());
        if (addend)
        {
            addend->To(commands, Rhi::State::ShaderRead);
            bindings.Texture(1, addend->GetTexture());
        }
        DrawFullscreen(commands, pipeline, target, bindings, load);
    };

    draw(m_threshold, m_downChain[0], hdrRT);
    for (int k = 0; k < k_numLevels - 1; ++k)
        draw(m_downsample, m_downChain[k + 1], m_downChain[k]);
    // Upsample from the smallest level, each time blending in the downsampled image of the same size.
    for (int k = k_numLevels - 2; k >= 0; --k)
        draw(m_upsample, m_upChain[k], k == k_numLevels - 2 ? m_downChain[k + 1] : m_upChain[k + 1], &m_downChain[k]);
    // Tent-upsample to full resolution, added to the scene.
    draw(m_composite, hdrRT, m_upChain[0], nullptr, Rhi::LoadOp::Load);
}

} // namespace SE
