#include "Engine/Renderer/ContactShadows.h"
#include "Engine/Renderer/Fullscreen.h"

namespace SE {

using namespace DirectX;

bool ContactShadows::Init(Rhi::Device& device)
{
    m_pipeline = CreateFullscreenPipeline(device, "Engine/Shaders/ContactShadows.hlsl", {}, Rhi::Format::R8_UNorm);
    m_pointSampler = device.CreateSampler({ Rhi::Filter::Point, Rhi::Filter::Point, Rhi::AddressMode::Clamp,
                                            Rhi::AddressMode::Clamp });
    return m_pipeline && m_pointSampler;
}

Rhi::TexturePtr ContactShadows::Compute(Rhi::Device& device, RenderTarget& scene, RenderTarget& normal,
                                        XMMATRIX view, XMMATRIX proj, XMFLOAT3 lightDirWorld, uint32_t frameIndex)
{
    if ((m_visibility.GetWidth() != scene.GetWidth() || m_visibility.GetHeight() != scene.GetHeight()) &&
        !m_visibility.Init(device, scene.GetWidth(), scene.GetHeight(), Rhi::Format::R8_UNorm))
        return nullptr;

    const XMVECTOR lWorld = XMVector3Normalize(XMLoadFloat3(&lightDirWorld));
    const XMVECTOR lView  = XMVector3Normalize(XMVector3TransformNormal(lWorld, view));
    const XMMATRIX invProj = XMMatrixInverse(nullptr, proj);

    ContactShadowCBData cb = {};
    XMStoreFloat4x4(&cb.proj, proj);
    XMStoreFloat4x4(&cb.invProj, invProj);
    XMStoreFloat3(&cb.lightDirView, lView);
    cb.rayLength  = rayLength;
    cb.screenSize = { static_cast<float>(scene.GetWidth()), static_cast<float>(scene.GetHeight()) };
    cb.thickness  = thickness;
    cb.strength   = strength;
    cb.fadeStart  = fadeStart;
    cb.fadeEnd    = fadeEnd;
    cb.stepCount  = static_cast<float>(steps < 4 ? 4 : steps);
    cb.frameIndex = static_cast<float>(frameIndex);

    Rhi::CommandList& commands = device.Commands();
    scene.DepthTo(commands, Rhi::State::ShaderRead);
    normal.To(commands, Rhi::State::ShaderRead);
    DrawFullscreen(commands, m_pipeline, m_visibility,
                   Rhi::Bindings()
                       .Constants(0, device.Constants(cb))
                       .Texture(0, scene.GetDepthTexture())
                       .Texture(1, normal.GetTexture())
                       .Sampler(0, m_pointSampler));
    m_visibility.To(commands, Rhi::State::ShaderRead);
    return m_visibility.GetTexture();
}

} // namespace SE
