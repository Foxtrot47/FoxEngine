#include "Engine/Renderer/TAA.h"
#include "Engine/Renderer/Fullscreen.h"

namespace SE {

static float Halton(uint32_t index, uint32_t base)
{
    float f = 1.0f, r = 0.0f;
    while (index > 0)
    {
        f /= static_cast<float>(base);
        r += f * static_cast<float>(index % base);
        index /= base;
    }
    return r;
}

bool TAA::Init(Rhi::Device& device, uint32_t width, uint32_t height)
{
    m_pipeline = CreateFullscreenPipeline(device, "Engine/Shaders/TAA.hlsl", {}, Rhi::Format::RGBA16_Float);
    m_pointSampler  = device.CreateSampler({ Rhi::Filter::Point, Rhi::Filter::Point, Rhi::AddressMode::Clamp,
                                            Rhi::AddressMode::Clamp });
    m_linearSampler = device.CreateSampler({ Rhi::Filter::Linear, Rhi::Filter::Linear, Rhi::AddressMode::Clamp,
                                             Rhi::AddressMode::Clamp });
    return m_pipeline && m_pointSampler && m_linearSampler && Resize(device, width, height);
}

bool TAA::Resize(Rhi::Device& device, uint32_t width, uint32_t height)
{
    m_historyValid = false;
    return m_resolveRT.Init(device, width, height, Rhi::Format::RGBA16_Float) &&
           m_historyRT.Init(device, width, height, Rhi::Format::RGBA16_Float);
}

DirectX::XMFLOAT2 TAA::NextJitter(uint32_t width, uint32_t height)
{
    m_jitterIndex = (m_jitterIndex % 8) + 1; // Halton indices 1..8
    const float jx = Halton(m_jitterIndex, 2) - 0.5f;
    const float jy = Halton(m_jitterIndex, 3) - 0.5f;
    return { jx * 2.0f / static_cast<float>(width),
             jy * 2.0f / static_cast<float>(height) };
}

void TAA::Apply(Rhi::Device& device, RenderTarget& sceneRT, RenderTarget& velocity,
                DirectX::XMMATRIX invViewProj, DirectX::XMMATRIX prevViewProj, float historyScale)
{
    const uint32_t w = sceneRT.GetWidth(), h = sceneRT.GetHeight();

    CBData cb = {};
    DirectX::XMStoreFloat4x4(&cb.invViewProj,  invViewProj);
    DirectX::XMStoreFloat4x4(&cb.prevViewProj, prevViewProj);
    cb.rcpFrameX   = 1.0f / static_cast<float>(w);
    cb.rcpFrameY   = 1.0f / static_cast<float>(h);
    cb.blendFactor = blendFactor;
    cb.reset       = m_historyValid ? 0.0f : 1.0f;
    cb.clampGamma  = clampGamma;
    cb.historyScale = historyScale;

    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    sceneRT.To(commands, State::ShaderRead);
    sceneRT.DepthTo(commands, State::ShaderRead);
    velocity.To(commands, State::ShaderRead);
    Rhi::Bindings inputs;
    inputs.Constants(0, device.Constants(cb))
        .Texture(0, sceneRT.GetTexture())
        .Texture(2, velocity.GetTexture())
        .Texture(3, sceneRT.GetDepthTexture())
        .Sampler(0, m_pointSampler)
        .Sampler(1, m_linearSampler);
    if (m_historyValid) // else the shader ignores it, and it may never have been written
    {
        m_historyRT.To(commands, State::ShaderRead);
        inputs.Texture(1, m_historyRT.GetTexture());
    }
    DrawFullscreen(commands, m_pipeline, m_resolveRT, inputs);

    // The resolved frame becomes both the new history and the scene image.
    m_resolveRT.To(commands, State::CopySource);
    for (RenderTarget* target : { &m_historyRT, &sceneRT })
    {
        target->To(commands, State::CopyDest);
        commands.CopyTexture(*target->GetTexture(), *m_resolveRT.GetTexture());
    }
    m_historyValid = true;
}

} // namespace SE
