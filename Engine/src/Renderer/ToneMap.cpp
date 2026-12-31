#include "Engine/Renderer/ToneMap.h"
#include "Engine/Renderer/Fullscreen.h"
#include "Engine/Renderer/Renderer.h"
#include <algorithm>
#include <cmath>

namespace SE {

namespace {
// EV100 range of the auto-exposure histogram: a moonless night to a sun glint.
constexpr float k_histMinEV = -10.0f;
constexpr float k_histMaxEV = 22.0f;
} // namespace

const std::vector<ToneMap::CurvePoint>& ToneMap::DefaultExposureCurve()
{
    // Krawczyk, Myszkowski & Seidel 2005 key value 1.03 - 2 / (log10(L + 1) + 2) over
    // the scene luminance L = 2^(EV100 - 3) cd/m2, as EV relative to its value in full
    // sun (EV100 15), scaled by 0.75: their key is for a linear display curve, and the
    // ACES toe already darkens a low key by about a further stop (at full scale a
    // moonlit Daytona averaged sRGB 3 of 255). Reference EV100 (ANSI exposure tables):
    // full sun 15, overcast 12, just after sunset 9-11, night street 7-8, home
    // interiors 5-7, full moonlight -3. Below EV100 6 the curve is about 0.3-0.8 EV
    // darker than Krawczyk's: at -3.3 a fully adapted moonlit Road Atlanta read as
    // dusk (road sRGB ~30, sky ~26); at -4.0 it reads as night (road ~16, sky ~14).
    static const std::vector<CurvePoint> curve = {
        { -6.0f, -4.3f }, { -3.0f, -4.0f }, { 0.0f, -3.2f }, { 3.0f, -1.9f },
        { 6.0f, -0.75f }, { 8.0f, -0.4f },  { 11.0f, -0.15f }, { 14.0f, 0.0f },
    };
    return curve;
}

float ToneMap::SelfLitRefExposure()
{
    return 0.18f * k_nitsPerUnit * std::exp2(3.0f - k_selfLitRefEV100);
}

float ToneMap::SelfLitScale(float preExposure, float weight)
{
    const float ref = SelfLitRefExposure();
    if (preExposure <= ref)
        return preExposure;
    return ref * std::pow(preExposure / ref, std::clamp(weight, 0.0f, 1.0f));
}

void ToneMap::ResetAutoExposure()
{
    m_exposureHistoryValid = false;
    m_preExposure = k_initialPreExposure;
    m_stats = {};
    m_readbacks = {};
}

float ToneMap::BeginFrame()
{
    ++m_frameIndex;
    PollExposureStats();
    float p = m_preExposure;
    if (!autoExposure)
        p = exposure;
    else if (m_stats.valid)
        p = m_stats.exposure;
    if (std::isfinite(p))
        m_preExposure = std::clamp(p, 1e-4f, 1e8f);
    return m_preExposure;
}

bool ToneMap::Init(Rhi::Device& device)
{
    using Rhi::Usage;
    const char* exposureShader = "Engine/Shaders/AutoExposure.hlsl";
    m_toneMap      = CreateFullscreenPipeline(device, "Engine/Shaders/ToneMap.hlsl", {}, device.BackBufferFormat());
    m_histogram    = device.CreatePipeline(Rhi::ComputePipelineDesc{ { exposureShader, "CS_Histogram", {} }, "exposure histogram" });
    m_adapt        = device.CreatePipeline(Rhi::ComputePipelineDesc{ { exposureShader, "CS_Adapt", {} }, "exposure adapt" });
    m_pointSampler = device.CreateSampler({ Rhi::Filter::Point, Rhi::Filter::Point, Rhi::AddressMode::Clamp,
                                            Rhi::AddressMode::Clamp });

    constexpr uint32_t k_histogramBins = 256;
    m_histogramBuffer = device.CreateBuffer({ k_histogramBins * sizeof(uint32_t), 0, Usage::ShaderRead | Usage::Storage,
                                              "exposure histogram" });
    // x = exposure, y = adapted EV100, z = metered EV100, w = compensation EV
    const float initial[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
    m_exposureBuffer = device.CreateBuffer({ sizeof(initial), sizeof(initial),
                                             Usage::ShaderRead | Usage::Storage | Usage::CopySource, "exposure" }, initial);
    return m_toneMap && m_histogram && m_adapt && m_pointSampler && m_histogramBuffer && m_exposureBuffer;
}

void ToneMap::MeterExposure(Rhi::Device& device, RenderTarget& hdr, float deltaTime,
                            RenderTarget* depth, float cameraNear, float cameraFar)
{
    if (!autoExposure)
    {
        m_stats.valid = false;
        m_readbacks = {};
        return;
    }

    const uint32_t width = hdr.GetWidth(), height = hdr.GetHeight();
    AutoExposureCBData cb = {};
    cb.width          = width;
    cb.height         = height;
    cb.minHistEV      = k_histMinEV;
    cb.invHistRange   = 1.0f / (k_histMaxEV - k_histMinEV);
    cb.histRange      = k_histMaxEV - k_histMinEV;
    cb.minEV100       = minEV100;
    cb.maxEV100       = (std::max)(minEV100, maxEV100);
    cb.biasEV         = std::log2((std::max)(0.0001f, exposure));
    cb.adaptSpeedUp   = (std::max)(0.01f, adaptSpeedUp);
    cb.adaptSpeedDown = (std::max)(0.01f, adaptSpeedDown);
    cb.deltaTime      = (std::max)(0.0f, deltaTime);
    cb.resetHistory   = m_exposureHistoryValid ? 0u : 1u;
    cb.nitsPerUnit    = k_nitsPerUnit;
    cb.invPreExposure = 1.0f / m_preExposure;
    cb.depthNearZ     = (std::max)(1e-4f, cameraNear);
    cb.depthFarZ      = (std::max)(cb.depthNearZ + 1e-4f, cameraFar);
    cb.depthWidth     = depth ? depth->GetWidth() : 0u;
    cb.depthHeight    = depth ? depth->GetHeight() : 0u;
    const std::vector<CurvePoint>& curve = exposureCurve.empty() ? DefaultExposureCurve() : exposureCurve;
    cb.curveCount = static_cast<uint32_t>((std::min)(curve.size(), size_t{ k_maxCurvePoints }));
    for (uint32_t i = 0; i < cb.curveCount; ++i)
    {
        cb.curve[i * 2]     = curve[i][0];
        cb.curve[i * 2 + 1] = curve[i][1];
    }

    using Rhi::State;
    Rhi::CommandList& commands = device.Commands();
    const auto move = [&commands](const Rhi::BufferPtr& buffer, State before, State after) {
        const Rhi::Barrier barrier = { nullptr, buffer.get(), before, after };
        commands.Barriers(&barrier, 1);
    };
    const Rhi::BufferSlice constants = device.Constants(cb);
    const Rhi::BufferSlice histogram = { m_histogramBuffer.get(), 0, m_histogramBuffer->Desc().size };
    const Rhi::BufferSlice exposed   = { m_exposureBuffer.get(), 0, m_exposureBuffer->Desc().size };

    // Pass 1: histogram
    hdr.To(commands, State::ShaderRead);
    Rhi::Bindings inputs;
    inputs.Constants(0, constants).Texture(0, hdr.GetTexture()).StorageBuffer(0, histogram);
    if (depth)
    {
        depth->DepthTo(commands, State::ShaderRead);
        inputs.Texture(1, depth->GetDepthTexture());
    }
    commands.ClearStorageBuffer(*m_histogramBuffer, 0);
    move(m_histogramBuffer, State::Storage, State::Storage);
    commands.SetPipeline(m_histogram);
    commands.SetBindings(inputs);
    commands.Dispatch((width + 15u) / 16u, (height + 15u) / 16u, 1u);

    // Pass 2: adapt exposure
    move(m_histogramBuffer, State::Storage, State::ShaderRead);
    move(m_exposureBuffer, m_exposureState, State::Storage);
    commands.SetPipeline(m_adapt);
    commands.SetBindings(Rhi::Bindings().Constants(0, constants).Buffer(0, histogram).StorageBuffer(0, exposed));
    commands.Dispatch(1u, 1u, 1u);
    move(m_histogramBuffer, State::ShaderRead, State::Storage);
    m_exposureHistoryValid = true;

    move(m_exposureBuffer, State::Storage, State::CopySource);
    if (m_readbacks.back())
        std::rotate(m_readbacks.begin(), m_readbacks.begin() + 1, m_readbacks.end());
    auto slot = std::find(m_readbacks.begin(), m_readbacks.end() - 1, nullptr);
    *slot = commands.ReadBuffer(exposed);
    move(m_exposureBuffer, State::CopySource, State::ShaderRead);
    m_exposureState = State::ShaderRead;
}

void ToneMap::PollExposureStats()
{
    // Newest finished copy wins; older unread ones are skipped.
    bool newest = true;
    for (size_t i = m_readbacks.size(); i-- > 0;)
    {
        if (!m_readbacks[i])
            continue;
        const auto* v = static_cast<const float*>(m_readbacks[i]->Data(waitForReadback && newest));
        newest = false;
        if (!v)
            continue;
        m_stats.valid          = true;
        m_stats.exposure       = v[0];
        m_stats.adaptedEV100   = v[1];
        m_stats.meteredEV100   = v[2];
        m_stats.compensationEV = v[3];
        // Keep only the ones after it.
        std::fill(m_readbacks.begin(), m_readbacks.begin() + i + 1, nullptr);
        std::rotate(m_readbacks.begin(), m_readbacks.begin() + i + 1, m_readbacks.end());
        return;
    }
}

void ToneMap::Apply(Rhi::Device& device, RenderTarget& hdr, const Rhi::TextureView& target)
{
    const bool useAuto = autoExposure && m_exposureHistoryValid;

    CBData cb = {};
    cb.exposure            = exposure;
    cb.op                  = static_cast<int>(op);
    cb.autoExposureEnabled = useAuto ? 1 : 0;
    cb.saturation          = saturation;
    cb.invPreExposure      = 1.0f / m_preExposure;
    cb.frameIndex          = m_frameIndex;
    cb.ditherLsb           = 1.0f / Renderer::k_displayMaxCode;

    // Temperature/tint to luminance-preserving RGB gains.
    float wr = 1.0f + 0.30f * temperature - 0.15f * tint;
    float wg = 1.0f + 0.30f * tint;
    float wb = 1.0f - 0.30f * temperature - 0.15f * tint;
    const float luma = 0.2126f * wr + 0.7152f * wg + 0.0722f * wb;
    cb.whiteBalance[0] = wr / luma;
    cb.whiteBalance[1] = wg / luma;
    cb.whiteBalance[2] = wb / luma;

    cb.contrast         = contrast;
    cb.vignette         = vignette;
    cb.vignetteFeather  = vignetteFeather;
    cb.purkinjeStrength = purkinje;
    cb.nitsPerUnit      = k_nitsPerUnit;

    Rhi::CommandList& commands = device.Commands();
    hdr.To(commands, Rhi::State::ShaderRead);
    Rhi::Bindings bindings;
    bindings.Constants(0, device.Constants(cb)).Texture(0, hdr.GetTexture()).Sampler(0, m_pointSampler);
    if (useAuto)
        bindings.Buffer(1, { m_exposureBuffer.get(), 0, m_exposureBuffer->Desc().size });
    DrawFullscreen(commands, m_toneMap, target, bindings);
}

} // namespace SE
