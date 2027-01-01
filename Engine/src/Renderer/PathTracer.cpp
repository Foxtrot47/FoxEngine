#include "Engine/Renderer/PathTracer.h"
#include "Engine/Core/CacheFile.h"
#include "Engine/Renderer/Fullscreen.h"
#include <cmath>

namespace SE {

using namespace DirectX;

void PathTracer::Init(Rhi::Device& device)
{
    Rhi::BlendState add;
    add.enable   = true;
    add.dstColor = add.dstAlpha = Rhi::BlendFactor::One;
    m_trace = CreateFullscreenPipeline(device, "Engine/Shaders/PathTrace.hlsl", { { "PATH_RESOLVE", "0" } },
                                       Rhi::Format::RGBA32_Float, add);
    m_resolve = CreateFullscreenPipeline(device, "Engine/Shaders/PathTrace.hlsl", { { "PATH_RESOLVE", "1" } },
                                         Rhi::Format::RGBA16_Float);
}

void PathTracer::Render(Rhi::Device& device, RenderTarget& target, const Rhi::Bindings& bindings, FXMMATRIX view,
                        CXMMATRIX proj, uint64_t sceneHash)
{
    if (!m_trace || !m_resolve)
        return;
    if (m_sum.GetWidth() != target.GetWidth() || m_sum.GetHeight() != target.GetHeight())
    {
        if (!m_sum.Init(device, target.GetWidth(), target.GetHeight(), Rhi::Format::RGBA32_Float))
            return;
        Restart();
    }
    struct
    {
        XMFLOAT4X4 invView, invProj;
        float      width, height;
        uint32_t   firstSample, samples, bounces;
        float      sunCosRadius, pad[2];
    } constants = {};
    XMStoreFloat4x4(&constants.invView, XMMatrixInverse(nullptr, view));
    XMStoreFloat4x4(&constants.invProj, XMMatrixInverse(nullptr, proj));
    constants.bounces = bounces;
    const uint64_t hash = HashBytes(&constants, sizeof(constants)) ^ sceneHash;
    if (hash != m_hash)
        Restart();
    m_hash = hash;
    constants.width        = static_cast<float>(target.GetWidth());
    constants.height       = static_cast<float>(target.GetHeight());
    constants.firstSample  = m_samples;
    constants.samples      = k_samplesPerFrame;
    constants.sunCosRadius = std::cos(XMConvertToRadians(0.27f));

    Rhi::Bindings trace = bindings;
    trace.Constants(0, device.Constants(constants));
    DrawFullscreen(device.Commands(), m_trace, m_sum, trace, m_samples == 0 ? Rhi::LoadOp::Clear : Rhi::LoadOp::Load);
    m_samples += k_samplesPerFrame;

    constants.firstSample = m_samples;
    m_sum.To(device.Commands(), Rhi::State::ShaderRead);
    Rhi::Bindings resolve = bindings;
    resolve.Constants(0, device.Constants(constants)).Texture(0, m_sum.GetTexture());
    DrawFullscreen(device.Commands(), m_resolve, target, resolve, Rhi::LoadOp::Load);
}

} // namespace SE
