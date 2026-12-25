#include "Engine/Renderer/RTAO.h"
#include "Engine/Core/Logger.h"

using namespace DirectX;

namespace SE {

void RTAO::Init(Rhi::Device& device, uint32_t width, uint32_t height)
{
    m_supported = false;
    if (!device.RayTracing())
        return;
    const auto pipeline = [&device](const char* pass) {
        Rhi::ComputePipelineDesc desc;
        desc.compute = { "Engine/Shaders/RTAO.hlsl", "CS_Main", { { "RTAO_PASS", pass } } };
        desc.name = std::string("RTAO ") + pass;
        return device.CreatePipeline(desc);
    };
    m_trace  = pipeline("0");
    m_finish = pipeline("1");
    if (m_trace && m_finish)
        Resize(device, width, height);
}

void RTAO::Resize(Rhi::Device& device, uint32_t width, uint32_t height)
{
    if (!m_trace || !m_finish)
        return;
    const auto texture = [&](Rhi::Format format, const char* name) {
        Rhi::TextureDesc desc;
        desc.width  = width;
        desc.height = height;
        desc.format = format;
        desc.usage  = Rhi::Usage::ShaderRead | Rhi::Usage::Storage;
        desc.name   = name;
        return device.CreateTexture(desc);
    };
    m_viewZ      = texture(Rhi::Format::R32_Float, "RTAO view z");
    m_normal     = texture(Rhi::Format::RGB10A2_UNorm, "RTAO normal");
    m_raw        = texture(Rhi::Format::R16_Float, "RTAO rays");
    m_visibility = texture(Rhi::Format::R16_Float, "RTAO");
    m_supported  = m_viewZ && m_normal && m_raw && m_visibility && m_denoiser.Init(device, width, height);
}

Rhi::TexturePtr RTAO::Compute(Rhi::Device& device, RenderTarget& scene, RenderTarget& normal, RenderTarget& velocity,
                              const RayScene& rays, FXMMATRIX view, CXMMATRIX proj, CXMMATRIX projNoJitter,
                              uint32_t frameIndex, float deltaTime)
{
    if (!m_supported)
        return nullptr;
    XMFLOAT4X4 p, centred;
    XMStoreFloat4x4(&p, proj);
    XMStoreFloat4x4(&centred, projNoJitter);
    const Rhi::TextureDesc& size = m_raw->Desc();
    Constants constants = {};
    XMStoreFloat4x4(&constants.invView, XMMatrixInverse(nullptr, view));
    // As in GTAO: ndc.xy = view.xy * P00/P11 / z + (P20, P21), the jitter.
    constants.ndcToView    = { 2.0f / p._11, -2.0f / p._22, -(1.0f + p._31) / p._11, (1.0f - p._32) / p._22 };
    constants.width        = static_cast<float>(size.width);
    constants.height       = static_cast<float>(size.height);
    constants.projC        = p._33;
    constants.projD        = p._43;
    constants.radius       = radius;
    constants.power        = power;
    constants.bounceAlbedo = bounceAlbedo;
    constants.skyZ         = Denoiser::k_range;
    constants.samples      = static_cast<uint32_t>(samples);
    constants.noiseIndex   = frameIndex;
    constants.pixelSpread  = 2.0f / (p._22 * constants.height);

    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    const Rhi::BufferSlice buffer = device.Constants(constants);
    const uint32_t groupsX = (size.width + 7) / 8, groupsY = (size.height + 7) / 8;
    const auto move = [&commands](std::initializer_list<Rhi::Texture*> textures, State before, State after) {
        for (Rhi::Texture* texture : textures)
        {
            const Rhi::Barrier barrier = { texture, nullptr, before, after };
            commands.Barriers(&barrier, 1);
        }
    };
    scene.DepthTo(commands, State::ShaderRead);
    normal.To(commands, State::ShaderRead);
    velocity.To(commands, State::ShaderRead);
    {
        Rhi::GpuScope scope(commands, "rtao_trace");
        move({ m_viewZ.get(), m_normal.get(), m_raw.get() }, State::Undefined, State::Storage);
        Rhi::Bindings bindings;
        rays.Bind(bindings);
        bindings.Constants(0, buffer).Texture(0, scene.GetDepthTexture()).Texture(1, normal.GetTexture());
        bindings.StorageTexture(0, m_viewZ).StorageTexture(1, m_normal).StorageTexture(2, m_raw);
        commands.SetPipeline(m_trace);
        commands.SetPassBindings(bindings);
        commands.Dispatch(groupsX, groupsY, 1);
        move({ m_viewZ.get(), m_normal.get(), m_raw.get() }, State::Storage, State::ShaderRead);
    }
    Rhi::TexturePtr visibility = m_raw;
    if (denoise)
    {
        Rhi::GpuScope scope(commands, "rtao_denoise");
        visibility = m_denoiser.Denoise(device, { velocity.GetTexture(), m_normal, m_viewZ, m_raw }, view, projNoJitter,
                                        { p._31 - centred._31, p._32 - centred._32 }, frameIndex, radius, deltaTime);
        if (!visibility)
        {
            m_supported = false; // already logged; GTAO takes over
            return nullptr;
        }
    }
    move({ m_visibility.get() }, State::Undefined, State::Storage);
    commands.SetPipeline(m_finish);
    commands.SetPassBindings(Rhi::Bindings().Constants(0, buffer).Texture(0, visibility).Texture(1, m_viewZ).StorageTexture(0, m_visibility));
    commands.Dispatch(groupsX, groupsY, 1);
    move({ m_visibility.get() }, State::Storage, State::ShaderRead);
    return m_visibility;
}

} // namespace SE
