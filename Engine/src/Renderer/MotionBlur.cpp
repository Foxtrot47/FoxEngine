#include "Engine/Renderer/MotionBlur.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/Fullscreen.h"
#include <algorithm>

namespace SE {

bool MotionBlur::Init(Rhi::Device& device, uint32_t width, uint32_t height)
{
    const char* shader = "Engine/Shaders/MotionBlur.hlsl";
    m_tileMax     = CreateFullscreenPipeline(device, shader, { { "MB_PASS", "0" } }, Rhi::Format::RG16_Float);
    m_neighborMax = CreateFullscreenPipeline(device, shader, { { "MB_PASS", "1" } }, Rhi::Format::RG16_Float);
    m_gather      = CreateFullscreenPipeline(device, shader, { { "MB_PASS", "2" } }, Rhi::Format::RGBA16_Float);
    m_pointSampler  = device.CreateSampler({ Rhi::Filter::Point, Rhi::Filter::Point, Rhi::AddressMode::Clamp,
                                             Rhi::AddressMode::Clamp });
    m_linearSampler = device.CreateSampler({ Rhi::Filter::Linear, Rhi::Filter::Linear, Rhi::AddressMode::Clamp,
                                             Rhi::AddressMode::Clamp });
    if (!m_tileMax || !m_neighborMax || !m_gather || !m_pointSampler || !m_linearSampler ||
        !Resize(device, width, height))
        return false;
    SE_LOG_INFO("MotionBlur initialised — %ux%u (%ux%u tiles)",
                width, height, m_tileMaxRT.GetWidth(), m_tileMaxRT.GetHeight());
    return true;
}

bool MotionBlur::Resize(Rhi::Device& device, uint32_t width, uint32_t height)
{
    const uint32_t w = (std::max)(1u, width);
    const uint32_t h = (std::max)(1u, height);
    const uint32_t tileW = (w + k_tileSize - 1u) / k_tileSize;
    const uint32_t tileH = (h + k_tileSize - 1u) / k_tileSize;
    return m_tileMaxRT.Init(device, tileW, tileH, Rhi::Format::RG16_Float) &&
           m_neighborMaxRT.Init(device, tileW, tileH, Rhi::Format::RG16_Float) &&
           m_blurRT.Init(device, w, h, Rhi::Format::RGBA16_Float);
}

void MotionBlur::Apply(Rhi::Device& device, RenderTarget& sceneHDR, RenderTarget& velocity, RenderTarget& depth,
                       const MotionBlurParams& params,
                       DirectX::XMMATRIX invViewProj,
                       DirectX::XMMATRIX prevViewProj,
                       float nearZ, float farZ)
{
    if (!params.enabled)
        return;
    const uint32_t w = sceneHDR.GetWidth();
    const uint32_t h = sceneHDR.GetHeight();
    if (m_blurRT.GetWidth() != w || m_blurRT.GetHeight() != h)
        Resize(device, w, h);

    MotionBlurCB cb = {};
    DirectX::XMStoreFloat4x4(&cb.invViewProj,  invViewProj);
    DirectX::XMStoreFloat4x4(&cb.prevViewProj, prevViewProj);
    cb.targetSizeX    = static_cast<float>(w);
    cb.targetSizeY    = static_cast<float>(h);
    cb.rcpTargetSizeX = 1.0f / cb.targetSizeX;
    cb.rcpTargetSizeY = 1.0f / cb.targetSizeY;
    cb.tileSizeX      = static_cast<float>(m_tileMaxRT.GetWidth());
    cb.tileSizeY      = static_cast<float>(m_tileMaxRT.GetHeight());
    cb.shutterScale   = (std::clamp)(params.shutterAngle, 1.0f, 360.0f) / 360.0f;
    cb.maxBlurPixels  = (std::clamp)(params.maxBlurPixels, 1.0f, 128.0f);
    cb.nearZ          = (std::max)(nearZ, 1e-4f);
    cb.farZ           = (std::max)(farZ, cb.nearZ + 1e-3f);
    cb.sampleCount    = (std::clamp)(params.samples, 4, 32);

    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    const Rhi::BufferSlice constants = device.Constants(cb);
    const auto bindings = [&] {
        return Rhi::Bindings().Constants(0, constants).Sampler(0, m_pointSampler).Sampler(1, m_linearSampler);
    };
    sceneHDR.To(commands, State::ShaderRead);
    velocity.To(commands, State::ShaderRead);
    depth.DepthTo(commands, State::ShaderRead);

    // Pass 0: tile max velocity (16x16 tiles)
    DrawFullscreen(commands, m_tileMax, m_tileMaxRT,
                   bindings().Texture(0, velocity.GetTexture()).Texture(1, depth.GetDepthTexture()));
    // Pass 1: 3x3 neighbour max velocity
    m_tileMaxRT.To(commands, State::ShaderRead);
    DrawFullscreen(commands, m_neighborMax, m_neighborMaxRT, bindings().Texture(0, m_tileMaxRT.GetTexture()));
    // Pass 2: depth-aware reconstruction gather
    m_neighborMaxRT.To(commands, State::ShaderRead);
    DrawFullscreen(commands, m_gather, m_blurRT,
                   bindings()
                       .Texture(0, sceneHDR.GetTexture())
                       .Texture(1, velocity.GetTexture())
                       .Texture(2, depth.GetDepthTexture())
                       .Texture(3, m_neighborMaxRT.GetTexture()));

    m_blurRT.To(commands, State::CopySource);
    sceneHDR.To(commands, State::CopyDest);
    commands.CopyTexture(*sceneHDR.GetTexture(), *m_blurRT.GetTexture());
}

} // namespace SE
