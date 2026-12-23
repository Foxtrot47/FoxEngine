#include "Engine/Renderer/GTAO.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/Fullscreen.h"
#include <algorithm>
#include <cmath>

using namespace DirectX;

namespace SE {

bool GTAO::Init(Rhi::Device& device, uint32_t width, uint32_t height)
{
    using Rhi::Format;
    const auto pass = [&device](const char* index, Format format, const Rhi::BlendState& blend = {}) {
        return CreateFullscreenPipeline(device, "Engine/Shaders/GTAO.hlsl", { { "GTAO_PASS", index } }, format, blend);
    };
    // Multiplied by the blender, because a pass cannot read the target it writes.
    Rhi::BlendState multiply;
    multiply.enable   = true;
    multiply.srcColor = Rhi::BlendFactor::Zero;
    multiply.dstColor = Rhi::BlendFactor::SrcColor;
    multiply.srcAlpha = Rhi::BlendFactor::Zero;
    multiply.dstAlpha = Rhi::BlendFactor::One;
    m_linearize  = pass("0", Format::R32_Float);
    m_downsample = pass("1", Format::R32_Float);
    m_main       = pass("2", Format::R16_Float);
    m_denoise    = pass("3", Format::R16_Float);
    m_apply      = pass("4", Format::RGBA16_Float, multiply);
    m_temporal   = pass("5", Format::RGBA16_Float);
    m_pointSampler = device.CreateSampler({ Rhi::Filter::Point, Rhi::Filter::Point, Rhi::AddressMode::Clamp,
                                            Rhi::AddressMode::Clamp });
    if (!m_linearize || !m_downsample || !m_main || !m_denoise || !m_apply || !m_temporal || !m_pointSampler ||
        !Resize(device, width, height))
        return false;
    SE_LOG_INFO("GTAO initialised — %ux%u", width, height);
    return true;
}

bool GTAO::Resize(Rhi::Device& device, uint32_t width, uint32_t height)
{
    using Rhi::Format;
    m_historyValid = false;

    Rhi::TextureDesc desc;
    desc.width  = width;
    desc.height = height;
    desc.format = Format::R32_Float;
    desc.usage  = Rhi::Usage::RenderTarget | Rhi::Usage::ShaderRead;
    desc.name   = "GTAO view z";
    for (uint32_t m = (std::min)(width, height); m > 1 && desc.mipLevels < k_depthMips; m >>= 1)
        ++desc.mipLevels;
    m_viewZ = device.CreateTexture(desc);

    // Float: the raw estimate is linear and may exceed 1 until it has been accumulated.
    return m_viewZ && m_aoA.Init(device, width, height, Format::R16_Float) &&
           m_aoB.Init(device, width, height, Format::R16_Float) &&
           m_history[0].Init(device, width, height, Format::RGBA16_Float) &&
           m_history[1].Init(device, width, height, Format::RGBA16_Float);
}

void GTAO::Apply(Rhi::Device& device, RenderTarget& hdrRT, RenderTarget& normal, RenderTarget& velocity,
                 XMMATRIX view, XMMATRIX proj, uint32_t frameIndex)
{
    const bool accumulate = temporalFrames > 1;
    // History is only meaningful when this is the frame right after the last one drawn.
    const bool historyUsable = accumulate && m_historyValid && frameIndex == m_lastFrame + 1;
    XMFLOAT4X4 p;
    XMStoreFloat4x4(&p, proj);

    // Row-vector convention: ndc.xy = view.xy * P00/P11 / z + (P20, P21) (the jitter).
    GTAOCBData cb = {};
    cb.ndcToView = { 2.0f / p._11, -2.0f / p._22,
                     -(1.0f + p._31) / p._11, (1.0f - p._32) / p._22 };
    cb.viewportW = static_cast<float>(m_aoA.GetWidth());
    cb.viewportH = static_cast<float>(m_aoA.GetHeight());
    cb.pixelW    = 1.0f / cb.viewportW;
    cb.pixelH    = 1.0f / cb.viewportH;
    cb.projC     = p._33;
    cb.projD     = p._43;
    cb.skyZ      = p._43 / (1.0f - p._33);
    cb.effectRadius    = radius;
    cb.falloffRange    = falloff;
    cb.finalPower      = power;
    cb.thinOccluder    = thinOccluder;
    cb.sampleDistPower = 2.0f;
    cb.mipOffset       = 3.3f;
    cb.maxScreenRadius = 0.25f * cb.viewportH;
    cb.bounceAlbedo    = bounceAlbedo;
    cb.directLightAO   = directLightAO;
    cb.sliceCount      = slices;
    cb.stepCount       = steps;
    cb.noiseIndex      = frameIndex;
    cb.applyFilter     = denoisePasses > 0 ? 1 : 0;
    cb.temporalFrames  = static_cast<float>(temporalFrames);
    cb.historyValid    = historyUsable ? 1 : 0;

    // The jitter is the projection's (P20, P21). The history sits on last frame's jittered
    // pixel grid: shift by the difference (uv: x right, y down).
    const XMFLOAT2 jitter = { p._31, p._32 };
    cb.jitterDeltaU = 0.5f * (m_prevJitter.x - jitter.x);
    cb.jitterDeltaV = -0.5f * (m_prevJitter.y - jitter.y);
    // This frame's view space -> last frame's.
    XMStoreFloat4x4(&cb.currToPrevView,
                    XMMatrixInverse(nullptr, view) * XMLoadFloat4x4(&m_prevView));
    XMStoreFloat4x4(&m_prevView, view);
    m_prevJitter = jitter;

    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    const Rhi::BufferSlice constants = device.Constants(cb);
    const auto bindings = [&] { return Rhi::Bindings().Constants(0, constants).Sampler(0, m_pointSampler); };
    hdrRT.DepthTo(commands, State::ShaderRead);
    normal.To(commands, State::ShaderRead);

    // Prefilter: linear view Z, then the mip chain, each level read by the next.
    const auto level = [&](uint32_t mip) {
        Rhi::TextureView one(m_viewZ);
        one.firstMip = mip;
        one.mipCount = 1;
        return one;
    };
    const Rhi::Barrier discard = { m_viewZ.get(), nullptr, State::Undefined, State::RenderTarget };
    commands.Barriers(&discard, 1);
    for (uint32_t mip = 0; mip < m_viewZ->Desc().mipLevels; ++mip)
    {
        const Rhi::TextureView source = mip == 0 ? Rhi::TextureView(hdrRT.GetDepthTexture()) : level(mip - 1);
        DrawFullscreen(commands, mip == 0 ? m_linearize : m_downsample, level(mip), bindings().Texture(0, source));
        const Rhi::Barrier written = { m_viewZ.get(), nullptr, State::RenderTarget, State::ShaderRead, mip, 1 };
        commands.Barriers(&written, 1);
    }

    // Horizon search -> raw visibility.
    DrawFullscreen(commands, m_main, m_aoA, bindings().Texture(0, m_viewZ).Texture(1, normal.GetTexture()));
    m_aoA.To(commands, State::ShaderRead);

    // Temporal accumulation: the filters below read the accumulated visibility, but the
    // history itself stays unfiltered so blur does not compound across frames.
    RenderTarget* ao = &m_aoA;
    if (accumulate)
    {
        RenderTarget& prev = m_history[m_historyIdx];
        RenderTarget& curr = m_history[m_historyIdx ^ 1u];
        velocity.To(commands, State::ShaderRead);
        Rhi::Bindings inputs = bindings();
        inputs.Texture(0, m_aoA.GetTexture()).Texture(2, level(0)).Texture(3, velocity.GetTexture());
        if (historyUsable) // else the shader ignores it, and it may never have been written
        {
            prev.To(commands, State::ShaderRead);
            inputs.Texture(1, prev.GetTexture());
        }
        DrawFullscreen(commands, m_temporal, curr, inputs);
        curr.To(commands, State::ShaderRead);
        m_historyIdx ^= 1u;
        m_historyValid = true;
        m_lastFrame    = frameIndex;
        ao = &curr;
    }

    const auto filtered = [&] {
        return bindings().Texture(0, ao->GetTexture()).Texture(1, m_viewZ).Texture(2, normal.GetTexture());
    };
    // Standalone denoise passes; the composite below is the last filter pass. The ping-pong
    // targets are never the accumulated history.
    for (int i = 1; i < denoisePasses; ++i)
    {
        RenderTarget& target = ao == &m_aoA ? m_aoB : m_aoA;
        DrawFullscreen(commands, m_denoise, target, filtered());
        target.To(commands, State::ShaderRead);
        ao = &target;
    }
    DrawFullscreen(commands, m_apply, hdrRT, filtered(), Rhi::LoadOp::Load);
}

} // namespace SE
