#include "Engine/Renderer/VolumetricFog.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/Fullscreen.h"
#include <algorithm>

using namespace DirectX;

namespace SE {

bool VolumetricFog::Init(Rhi::Device& device, uint32_t width, uint32_t height)
{
    // Fog holds in-scatter in rgb and transmittance in alpha: Final = Src.rgb + Dest * Src.a
    Rhi::BlendState composite;
    composite.enable   = true;
    composite.dstColor = Rhi::BlendFactor::SrcAlpha;
    m_march    = CreateFullscreenPipeline(device, "Engine/Shaders/VolumetricFog.hlsl", {}, Rhi::Format::RGBA16_Float);
    m_upsample = CreateFullscreenPipeline(device, "Engine/Shaders/VolumetricFogUpsample.hlsl", {},
                                          Rhi::Format::RGBA16_Float, composite);
    m_pointSampler = device.CreateSampler({ Rhi::Filter::Point, Rhi::Filter::Point, Rhi::AddressMode::Clamp,
                                            Rhi::AddressMode::Clamp });
    m_skySampler   = device.CreateSampler({ Rhi::Filter::Linear, Rhi::Filter::Linear, Rhi::AddressMode::Wrap,
                                       Rhi::AddressMode::Clamp });
    return m_march && m_upsample && m_pointSampler && m_skySampler && Resize(device, width, height);
}

bool VolumetricFog::Resize(Rhi::Device& device, uint32_t width, uint32_t height)
{
    // The march is ALU-bound, so quarter the pixel count and reconstruct with a
    // depth-aware upsample at composite time.
    return m_fogRT.Init(device, (std::max)(width / 2, 1u), (std::max)(height / 2, 1u), Rhi::Format::RGBA16_Float);
}

void VolumetricFog::Apply(Rhi::Device& device,
                          RenderTarget& hdrRT,
                          const Rhi::TextureView& cascades,
                          const Rhi::SamplerPtr& cascadeSampler,
                          const Rhi::TextureView& sky,
                          const Rhi::TextureView& spotShadow,
                          const Rhi::SamplerPtr& spotShadowSampler,
                          XMFLOAT4 spotAtlasRect,
                          XMMATRIX view,
                          XMMATRIX proj,
                          XMFLOAT3 cameraPos,
                          XMFLOAT3 lightDir,
                          XMFLOAT3 lightColor,
                          XMFLOAT3 spotPosition,
                          XMFLOAT3 spotDirection,
                          XMFLOAT3 spotColor,
                          float spotRange,
                          float spotInnerCos,
                          float spotOuterCos,
                          float spotShadowBias,
                          float spotVolumetricIntensity,
                          int spotEnabled,
                          XMMATRIX spotViewProj,
                          const XMMATRIX cascadeVP[4],
                          const float splitFar[4], float deltaTime)
{
    if (!enabled) return;

    XMMATRIX viewProj    = XMMatrixMultiply(view, proj);
    XMMATRIX invViewProj = XMMatrixInverse(nullptr, viewProj);

    FogCBData cb = {};
    XMStoreFloat4x4(&cb.invViewProj, invViewProj);
    XMStoreFloat4x4(&cb.view, view);
    for (int i = 0; i < 4; ++i)
        XMStoreFloat4x4(&cb.cascadeVP[i], cascadeVP[i]);
    cb.cascadeSplits    = { splitFar[0], splitFar[1], splitFar[2], splitFar[3] };
    cb.cameraPos        = cameraPos;
    cb.density          = density;
    cb.lightDir         = lightDir;
    cb.anisotropy       = anisotropy;
    cb.lightColor       = lightColor;
    cb.stepCount        = (float)(steps < 1 ? 1 : steps);
    cb.fogAmbient       = { ambientColor[0], ambientColor[1], ambientColor[2] };
    cb.ambientIntensity = ambientIntensity;
    cb.screenSize       = { static_cast<float>(m_fogRT.GetWidth()), static_cast<float>(m_fogRT.GetHeight()) };
    cb.maxDistance      = maxDistance;
    cb.scatterIntensity = scatterIntensity;
    cb.heightFalloff    = heightFalloff;
    cb.heightBase       = heightBase;
    cb.noiseStrength    = noiseStrength;
    cb.noiseScale       = noiseScale;
    cb.noiseTime        = m_noiseTime;
    cb.nearClearDistance = nearClearDistance;
    cb.distanceDensity   = distanceDensity;
    cb.referenceLuminance = (std::max)(1e-6f, referenceLuminance);
    cb.preExposure     = preExposure;
    cb.envDecode       = envDecode;
    XMStoreFloat4x4(&cb.spotViewProj, spotViewProj);
    cb.spotPosition    = spotPosition;
    cb.spotRange       = spotRange;
    cb.spotDirection   = spotDirection;
    cb.spotOuterCos    = spotOuterCos;
    cb.spotColor       = spotColor;
    cb.spotInnerCos    = spotInnerCos;
    cb.spotShadowBias  = spotShadowBias;
    cb.spotVolumetricIntensity = spotVolumetricIntensity;
    cb.spotEnabled     = spotEnabled;
    cb.spotAtlasRect   = spotAtlasRect;
    m_noiseTime += noiseSpeed * deltaTime;

    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    hdrRT.DepthTo(commands, State::ShaderRead);
    DrawFullscreen(commands, m_march, m_fogRT,
                   Rhi::Bindings()
                       .Constants(0, device.Constants(cb))
                       .Texture(0, hdrRT.GetDepthTexture())
                       .Texture(1, cascades)
                       .Texture(2, sky)
                       .Texture(3, spotShadow)
                       .Sampler(0, m_pointSampler)
                       .Sampler(1, cascadeSampler)
                       .Sampler(2, m_skySampler)
                       .Sampler(3, spotShadowSampler));

    // Depth-aware upsample + composite into the HDR buffer.
    UpsampleCBData up = {};
    up.lowResSize    = cb.screenSize;
    up.invLowResSize = { 1.0f / cb.screenSize.x, 1.0f / cb.screenSize.y };
    m_fogRT.To(commands, State::ShaderRead);
    DrawFullscreen(commands, m_upsample, hdrRT,
                   Rhi::Bindings()
                       .Constants(0, device.Constants(up))
                       .Texture(0, m_fogRT.GetTexture())
                       .Texture(1, hdrRT.GetDepthTexture())
                       .Sampler(0, m_pointSampler),
                   Rhi::LoadOp::Load);
}

} // namespace SE
