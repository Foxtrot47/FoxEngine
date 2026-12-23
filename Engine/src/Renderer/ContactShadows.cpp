#include "Engine/Renderer/ContactShadows.h"
#include "Engine/Renderer/Fullscreen.h"

namespace SE {

using namespace DirectX;

bool ContactShadows::Init(Rhi::Device& device)
{
    // Multiplied by the blender, because a pass cannot read the target it writes.
    Rhi::BlendState multiply;
    multiply.enable   = true;
    multiply.srcColor = Rhi::BlendFactor::DstColor;
    multiply.srcAlpha = Rhi::BlendFactor::Zero;
    multiply.dstAlpha = Rhi::BlendFactor::One;
    m_pipeline = CreateFullscreenPipeline(device, "Engine/Shaders/ContactShadows.hlsl", {}, Rhi::Format::RGBA16_Float, multiply);
    m_pointSampler = device.CreateSampler({ Rhi::Filter::Point, Rhi::Filter::Point, Rhi::AddressMode::Clamp,
                                            Rhi::AddressMode::Clamp });
    return m_pipeline && m_pointSampler;
}

void ContactShadows::Apply(Rhi::Device& device, RenderTarget& hdrRT, RenderTarget& normal,
                           XMMATRIX view, XMMATRIX proj, XMFLOAT3 lightDirWorld, uint32_t frameIndex)
{
    if (!enabled || strength <= 0.001f)
        return;

    const XMVECTOR lWorld = XMVector3Normalize(XMLoadFloat3(&lightDirWorld));
    const XMVECTOR lView  = XMVector3Normalize(XMVector3TransformNormal(lWorld, view));
    const XMMATRIX invProj = XMMatrixInverse(nullptr, proj);

    ContactShadowCBData cb = {};
    XMStoreFloat4x4(&cb.proj, proj);
    XMStoreFloat4x4(&cb.invProj, invProj);
    XMStoreFloat3(&cb.lightDirView, lView);
    cb.rayLength  = rayLength;
    cb.screenSize = { static_cast<float>(hdrRT.GetWidth()), static_cast<float>(hdrRT.GetHeight()) };
    cb.thickness  = thickness;
    cb.strength   = strength;
    cb.fadeStart  = fadeStart;
    cb.fadeEnd    = fadeEnd;
    cb.stepCount  = static_cast<float>(steps < 4 ? 4 : steps);
    cb.frameIndex = static_cast<float>(frameIndex);

    Rhi::CommandList& commands = device.Commands();
    hdrRT.DepthTo(commands, Rhi::State::ShaderRead);
    normal.To(commands, Rhi::State::ShaderRead);
    DrawFullscreen(commands, m_pipeline, hdrRT,
                   Rhi::Bindings()
                       .Constants(0, device.Constants(cb))
                       .Texture(0, hdrRT.GetDepthTexture())
                       .Texture(1, normal.GetTexture())
                       .Sampler(0, m_pointSampler),
                   Rhi::LoadOp::Load);
}

} // namespace SE
