#include "Engine/Renderer/PrepassRays.h"

using namespace DirectX;

namespace SE {

bool PrepassRays::Init(Rhi::Device& device, const Rhi::ShaderDesc& shader, Denoiser::Signal signal, const std::string& name)
{
    m_name = name;
    m_traceScope = name + "_trace";
    m_denoiseScope = name + "_denoise";
    m_signal = signal;
    m_trace = device.RayTracing() && Denoiser::IsAvailable() ? device.CreatePipeline(Rhi::ComputePipelineDesc{ shader, name }) : nullptr;
    return m_trace != nullptr;
}

void PrepassRays::Resize(uint32_t width, uint32_t height)
{
    Release();
    m_width  = width;
    m_height = height;
}

void PrepassRays::Release()
{
    m_viewZ.reset();
    m_normal.reset();
    m_raw.reset();
    m_denoiser.Release();
}

bool PrepassRays::CreateTextures(Rhi::Device& device)
{
    const auto texture = [&](Rhi::Format format, const char* name) {
        Rhi::TextureDesc desc;
        desc.width  = m_width;
        desc.height = m_height;
        desc.format = format;
        desc.usage  = Rhi::Usage::ShaderRead | Rhi::Usage::Storage;
        desc.name   = m_name + name;
        return device.CreateTexture(desc);
    };
    m_viewZ  = texture(Rhi::Format::R32_Float, " view z");
    m_normal = texture(Rhi::Format::RGB10A2_UNorm, " normal");
    m_raw    = texture(m_signal == Denoiser::Signal::Occlusion ? Rhi::Format::R16_Float : Rhi::Format::RGBA16_Float, " rays");
    if (m_viewZ && m_normal && m_raw && m_denoiser.Init(device, m_signal, m_width, m_height))
        return true;
    Release();
    return false;
}

void PrepassRays::Dispatch(Rhi::CommandList& commands) const
{
    const Rhi::TextureDesc& size = m_raw->Desc();
    commands.Dispatch((size.width + 7) / 8, (size.height + 7) / 8, 1);
}

Rhi::TexturePtr PrepassRays::Trace(Rhi::Device& device, const Frame& frame, const Settings& settings, Rhi::Bindings bindings)
{
    if (!m_raw && !CreateTextures(device))
        return nullptr;
    XMFLOAT4X4 p, centred;
    XMStoreFloat4x4(&p, frame.proj);
    XMStoreFloat4x4(&centred, frame.projNoJitter);
    const Rhi::TextureDesc& size = m_raw->Desc();
    ConstantData constants = {};
    XMStoreFloat4x4(&constants.invView, XMMatrixInverse(nullptr, frame.view));
    // As in GTAO: ndc.xy = view.xy * P00/P11 / z + (P20, P21), the jitter.
    constants.ndcToView   = { 2.0f / p._11, -2.0f / p._22, -(1.0f + p._31) / p._11, (1.0f - p._32) / p._22 };
    constants.width       = static_cast<float>(size.width);
    constants.height      = static_cast<float>(size.height);
    constants.projC       = p._33;
    constants.projD       = p._43;
    constants.skyZ        = Denoiser::k_range;
    constants.pixelSpread = 2.0f / (p._22 * constants.height);
    constants.samples     = settings.samples;
    constants.noiseIndex  = frame.frameIndex;
    constants.params      = settings.params;
    const bool halfRate   = settings.halfRate && settings.denoise;
    constants.halfRate    = halfRate;
    m_constants = device.Constants(constants);

    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    const auto move = [&](State before, State after) {
        const Rhi::Barrier barriers[] = { { m_viewZ.get(), nullptr, before, after }, { m_normal.get(), nullptr, before, after },
                                          { m_raw.get(), nullptr, before, after } };
        commands.Barriers(barriers, 3);
    };
    frame.scene.DepthTo(commands, State::ShaderRead);
    frame.normal.To(commands, State::ShaderRead);
    frame.velocity.To(commands, State::ShaderRead);
    {
        Rhi::GpuScope scope(commands, m_traceScope.c_str());
        move(State::Undefined, State::Storage);
        frame.rays.Bind(bindings);
        bindings.Constants(0, m_constants).Texture(0, frame.scene.GetDepthTexture()).Texture(1, frame.normal.GetTexture());
        bindings.StorageTexture(0, m_viewZ).StorageTexture(1, m_normal).StorageTexture(2, m_raw);
        commands.SetPipeline(m_trace);
        commands.SetPassBindings(bindings);
        const uint32_t columns = halfRate ? (size.width + 1) / 2 : size.width;
        commands.Dispatch((columns + 7) / 8, (size.height + 7) / 8, 1);
        move(State::Storage, State::ShaderRead);
    }
    if (!settings.denoise)
        return m_raw;
    Rhi::GpuScope scope(commands, m_denoiseScope.c_str());
    return m_denoiser.Denoise(device, { frame.velocity.GetTexture(), m_normal, m_viewZ, m_raw }, frame.view, frame.projNoJitter,
                              { p._31 - centred._31, p._32 - centred._32 }, frame.frameIndex, settings.radius, frame.deltaTime, halfRate);
}

} // namespace SE
