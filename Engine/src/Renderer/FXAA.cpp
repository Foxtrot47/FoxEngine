#include "Engine/Renderer/FXAA.h"
#include "Engine/Renderer/Fullscreen.h"
#include "Engine/Renderer/Renderer.h"

namespace SE {

bool FXAA::Init(Rhi::Device& device)
{
    m_pipeline = CreateFullscreenPipeline(device, "Engine/Shaders/FXAA.hlsl", {}, device.BackBufferFormat());
    // It blends by sampling between two pixels.
    m_sampler  = device.CreateSampler({ Rhi::Filter::Linear, Rhi::Filter::Point, Rhi::AddressMode::Clamp,
                                        Rhi::AddressMode::Clamp });
    return m_pipeline && m_sampler;
}

void FXAA::Apply(Rhi::Device& device, RenderTarget& ldr, const Rhi::TextureView& target)
{
    CBData cb = {};
    cb.rcpFrameX        = 1.0f / static_cast<float>(ldr.GetWidth());
    cb.rcpFrameY        = 1.0f / static_cast<float>(ldr.GetHeight());
    cb.subpixQuality    = subpixQuality;
    cb.edgeThreshold    = edgeThreshold;
    cb.edgeThresholdMin = edgeThresholdMin;

    Rhi::CommandList& commands = device.Commands();
    ldr.To(commands, Rhi::State::ShaderRead);
    DrawFullscreen(commands, m_pipeline, target,
                   Rhi::Bindings().Constants(0, device.Constants(cb)).Texture(0, ldr.GetTexture()).Sampler(0, m_sampler));
}

} // namespace SE
