#include "Engine/Renderer/ToneMap.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Core/Logger.h"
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

float ToneMap::BeginFrame()
{
    ++m_frameIndex;
    float p = m_preExposure;
    if (!autoExposure)
        p = exposure;
    else if (m_stats.valid)
        p = m_stats.exposure;
    if (std::isfinite(p))
        m_preExposure = std::clamp(p, 1e-4f, 1e8f);
    return m_preExposure;
}

bool ToneMap::Init(Rhi::Device& device, ShaderLibrary& shaders)
{
    m_perm = shaders.Get("Engine/Shaders/ToneMap.hlsl");
    if (!m_perm) { SE_LOG_ERROR("ToneMap: failed to load shader"); return false; }

    if (!m_cb.Create(device))           return false;
    if (!m_quad.Init(device, shaders))  return false;

    // GPU auto-exposure resources (optional fallback if CS fails).
    m_histCS  = shaders.GetCS("Engine/Shaders/AutoExposure.hlsl", "CS_Histogram");
    m_adaptCS = shaders.GetCS("Engine/Shaders/AutoExposure.hlsl", "CS_Adapt");
    if (m_histCS && m_adaptCS && m_autoCB.Create(device))
    {
        constexpr UINT kHistBins = 256;
        D3D11_BUFFER_DESC hd = {};
        hd.ByteWidth           = kHistBins * sizeof(uint32_t);
        hd.Usage               = D3D11_USAGE_DEFAULT;
        hd.BindFlags           = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        hd.MiscFlags           = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        if (SUCCEEDED(D3D11(device)->CreateBuffer(&hd, nullptr, &m_histBuffer)))
        {
            D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
            srvd.Format               = DXGI_FORMAT_R32_TYPELESS;
            srvd.ViewDimension        = D3D11_SRV_DIMENSION_BUFFEREX;
            srvd.BufferEx.NumElements = kHistBins;
            srvd.BufferEx.Flags       = D3D11_BUFFEREX_SRV_FLAG_RAW;
            D3D11(device)->CreateShaderResourceView(m_histBuffer.Get(), &srvd, &m_histSRV);

            D3D11_UNORDERED_ACCESS_VIEW_DESC uavd = {};
            uavd.Format              = DXGI_FORMAT_R32_TYPELESS;
            uavd.ViewDimension       = D3D11_UAV_DIMENSION_BUFFER;
            uavd.Buffer.NumElements  = kHistBins;
            uavd.Buffer.Flags        = D3D11_BUFFER_UAV_FLAG_RAW;
            D3D11(device)->CreateUnorderedAccessView(m_histBuffer.Get(), &uavd, &m_histUAV);
        }

        // x = exposure, y = adapted EV100, z = metered EV100, w = compensation EV
        const float initial[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
        D3D11_SUBRESOURCE_DATA initData = {};
        initData.pSysMem = initial;

        D3D11_BUFFER_DESC ed = {};
        ed.ByteWidth           = sizeof(initial);
        ed.Usage               = D3D11_USAGE_DEFAULT;
        ed.BindFlags           = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        ed.MiscFlags           = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        ed.StructureByteStride = sizeof(initial);
        if (SUCCEEDED(D3D11(device)->CreateBuffer(&ed, &initData, &m_exposureBuffer)))
        {
            D3D11_SHADER_RESOURCE_VIEW_DESC srvd = {};
            srvd.Format              = DXGI_FORMAT_UNKNOWN;
            srvd.ViewDimension       = D3D11_SRV_DIMENSION_BUFFER;
            srvd.Buffer.NumElements  = 1;
            D3D11(device)->CreateShaderResourceView(m_exposureBuffer.Get(), &srvd, &m_exposureSRV);

            D3D11_UNORDERED_ACCESS_VIEW_DESC uavd = {};
            uavd.Format             = DXGI_FORMAT_UNKNOWN;
            uavd.ViewDimension      = D3D11_UAV_DIMENSION_BUFFER;
            uavd.Buffer.NumElements = 1;
            D3D11(device)->CreateUnorderedAccessView(m_exposureBuffer.Get(), &uavd, &m_exposureUAV);

            D3D11_BUFFER_DESC sd = ed;
            sd.Usage          = D3D11_USAGE_STAGING;
            sd.BindFlags      = 0;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            for (auto& staging : m_statsStaging)
                D3D11(device)->CreateBuffer(&sd, nullptr, &staging);
        }
    }

    return true;
}

void ToneMap::MeterExposure(ID3D11DeviceContext* ctx,
                            ID3D11ShaderResourceView* hdrSRV,
                            uint32_t width, uint32_t height,
                            float deltaTime,
                            ID3D11ShaderResourceView* depthSRV,
                            uint32_t depthWidth, uint32_t depthHeight,
                            float cameraNear, float cameraFar)
{
    const bool available = m_histCS && m_adaptCS && m_histSRV && m_histUAV &&
                           m_exposureSRV && m_exposureUAV;
    if (!autoExposure || !available)
    {
        m_stats.valid = false;
        return;
    }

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
    cb.depthWidth     = depthSRV ? depthWidth : 0u;
    cb.depthHeight    = depthSRV ? depthHeight : 0u;
    const std::vector<CurvePoint>& curve = exposureCurve.empty() ? DefaultExposureCurve() : exposureCurve;
    cb.curveCount = static_cast<uint32_t>((std::min)(curve.size(), size_t{ k_maxCurvePoints }));
    for (uint32_t i = 0; i < cb.curveCount; ++i)
    {
        cb.curve[i * 2]     = curve[i][0];
        cb.curve[i * 2 + 1] = curve[i][1];
    }
    m_autoCB.Update(ctx, cb);

    const UINT zeros[4] = { 0, 0, 0, 0 };
    ctx->ClearUnorderedAccessViewUint(m_histUAV.Get(), zeros);

    // Pass 1: histogram
    m_autoCB.BindCS(ctx, 0);
    ctx->CSSetShader(m_histCS->Get(), nullptr, 0);
    ID3D11ShaderResourceView* histInputs[2] = { hdrSRV, cb.depthWidth ? depthSRV : nullptr };
    ctx->CSSetShaderResources(0, 2, histInputs);
    ctx->CSSetUnorderedAccessViews(0, 1, m_histUAV.GetAddressOf(), nullptr);
    ctx->Dispatch((width + 15u) / 16u, (height + 15u) / 16u, 1u);

    ID3D11ShaderResourceView* nullSRVs[2] = {};
    ID3D11UnorderedAccessView* nullUAV = nullptr;
    ctx->CSSetShaderResources(0, 2, nullSRVs);
    ctx->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);

    // Pass 2: adapt exposure
    ctx->CSSetShader(m_adaptCS->Get(), nullptr, 0);
    ctx->CSSetShaderResources(0, 1, m_histSRV.GetAddressOf());
    ctx->CSSetUnorderedAccessViews(0, 1, m_exposureUAV.GetAddressOf(), nullptr);
    ctx->Dispatch(1u, 1u, 1u);

    ctx->CSSetShaderResources(0, 1, nullSRVs);
    ctx->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
    ctx->CSSetShader(nullptr, nullptr, 0);

    m_exposureHistoryValid = true;

    if (m_statsStaging[m_statsWriteIdx])
    {
        ctx->CopyResource(m_statsStaging[m_statsWriteIdx].Get(), m_exposureBuffer.Get());
        m_statsSlotSeq[m_statsWriteIdx] = m_statsNextSeq++;
        m_statsWriteIdx = (m_statsWriteIdx + 1) % k_statsSlots;
    }
    PollExposureStats(ctx);
}

void ToneMap::PollExposureStats(ID3D11DeviceContext* ctx)
{
    // Newest finished copy wins; older unread ones are skipped.
    uint64_t bestSeq = 0;
    for (uint32_t i = 0; i < k_statsSlots; ++i)
    {
        if (m_statsSlotSeq[i] <= m_statsReadSeq || m_statsSlotSeq[i] <= bestSeq)
            continue;
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        const bool newest = m_statsSlotSeq[i] + 1 == m_statsNextSeq;
        const UINT flags = waitForReadback && newest ? 0u : D3D11_MAP_FLAG_DO_NOT_WAIT;
        if (FAILED(ctx->Map(m_statsStaging[i].Get(), 0, D3D11_MAP_READ, flags, &mapped)))
            continue;
        const float* v = static_cast<const float*>(mapped.pData);
        m_stats.valid          = true;
        m_stats.exposure       = v[0];
        m_stats.adaptedEV100   = v[1];
        m_stats.meteredEV100   = v[2];
        m_stats.compensationEV = v[3];
        ctx->Unmap(m_statsStaging[i].Get(), 0);
        bestSeq = m_statsSlotSeq[i];
    }
    if (bestSeq > 0)
        m_statsReadSeq = bestSeq;
}

void ToneMap::Apply(ID3D11DeviceContext* ctx,
                    ID3D11ShaderResourceView* hdrSRV,
                    uint32_t width, uint32_t height)
{
    const bool useAuto = autoExposure && m_exposureHistoryValid && m_exposureSRV;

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
    m_cb.Update(ctx, cb);
    m_cb.BindPS(ctx, 0);

    D3D11_VIEWPORT vp = {};
    vp.Width    = static_cast<float>(width);
    vp.Height   = static_cast<float>(height);
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);

    ID3D11ShaderResourceView* srvs[2] = { hdrSRV, useAuto ? m_exposureSRV.Get() : nullptr };
    ctx->PSSetShaderResources(0, 2, srvs);

    m_quad.Draw(ctx, m_perm);

    ID3D11ShaderResourceView* nullSRVs[2] = { nullptr, nullptr };
    ctx->PSSetShaderResources(0, 2, nullSRVs);
}

} // namespace SE
