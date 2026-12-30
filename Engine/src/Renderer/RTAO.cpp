#include "Engine/Renderer/RTAO.h"

namespace SE {

void RTAO::Init(Rhi::Device& device, uint32_t width, uint32_t height)
{
    m_supported = false;
    const auto shader = [](const char* pass) {
        return Rhi::ShaderDesc{ "Engine/Shaders/RTAO.hlsl", "CS_Main", { { "RTAO_PASS", pass } }, nullptr };
    };
    if (!m_rays.Init(device, shader("0"), Denoiser::Signal::Occlusion, "rtao"))
        return;
    m_finish = device.CreatePipeline(Rhi::ComputePipelineDesc{ shader("1"), "rtao finish" });
    Resize(width, height);
}

void RTAO::Resize(uint32_t width, uint32_t height)
{
    Release();
    m_rays.Resize(width, height);
    m_supported = m_finish != nullptr;
}

void RTAO::Release()
{
    m_visibility.reset();
    m_rays.Release();
}

Rhi::TexturePtr RTAO::Compute(Rhi::Device& device, const PrepassRays::Frame& frame)
{
    PrepassRays::Settings settings;
    settings.samples = static_cast<uint32_t>(samples);
    settings.params  = { radius, power, bounceAlbedo, 0.0f };
    settings.radius  = radius;
    settings.denoise = denoise;
    settings.halfRate = halfRate;
    const Rhi::TexturePtr visibility = m_rays.Trace(device, frame, settings);
    if (visibility && !m_visibility)
    {
        Rhi::TextureDesc desc = m_rays.ViewZ()->Desc();
        desc.format  = Rhi::Format::R16_Float;
        desc.name    = "rtao";
        m_visibility = device.CreateTexture(desc);
    }
    if (!visibility || !m_visibility)
    {
        m_supported = false; // already logged; GTAO takes over
        return nullptr;
    }
    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    const Rhi::Barrier write = { m_visibility.get(), nullptr, State::Undefined, State::Storage };
    commands.Barriers(&write, 1);
    commands.SetPipeline(m_finish);
    commands.SetPassBindings(Rhi::Bindings().Constants(0, m_rays.Constants()).Texture(2, visibility).Texture(3, m_rays.ViewZ())
                                 .StorageTexture(0, m_visibility));
    m_rays.Dispatch(commands);
    const Rhi::Barrier read = { m_visibility.get(), nullptr, State::Storage, State::ShaderRead };
    commands.Barriers(&read, 1);
    return m_visibility;
}

} // namespace SE
