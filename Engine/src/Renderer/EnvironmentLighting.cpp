#include "Engine/Renderer/EnvironmentLighting.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Core/Logger.h"
#include <DirectXPackedVector.h>
#include <algorithm>
#include <cmath>

namespace SE {

bool EnvironmentLighting::Init(Rhi::Device& device, ShaderLibrary& shaders)
{
    m_filterPerm = shaders.Get("Engine/Shaders/EnvironmentFilter.hlsl");
    if (!m_filterPerm || !m_quad.Init(device, shaders) || !m_cb.Create(device))
        return false;

    D3D11_SAMPLER_DESC desc = {};
    desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    desc.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
    desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(D3D11(device)->CreateSamplerState(&desc, &m_sampler)))
        return false;

    m_brdfLutReady = false;
    return CreateBRDFLut(device);
}

EnvironmentLighting::FilterCB EnvironmentLighting::MakeCB(const Params& params, float sourceMips)
{
    FilterCB cb = {};
    const float rad = DirectX::XMConvertToRadians(params.rotationDegrees);
    cb.sourceMipCount = sourceMips;
    cb.rotationCos = std::cos(rad);
    cb.rotationSin = std::sin(rad);
    cb.intensity = (std::max)(0.0f, params.intensity);
    return cb;
}

bool EnvironmentLighting::CreateFilteredTarget(
    Rhi::Device& device, uint32_t width, uint32_t height, uint32_t mipLevels,
    Microsoft::WRL::ComPtr<ID3D11Texture2D>& texture,
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& srv,
    std::vector<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>>& rtvs)
{
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = width;
    td.Height = height;
    td.MipLevels = mipLevels;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(D3D11(device)->CreateTexture2D(&td, nullptr, &texture)))
        return false;

    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = td.Format;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = mipLevels;
    if (FAILED(D3D11(device)->CreateShaderResourceView(texture.Get(), &sd, &srv)))
        return false;

    rtvs.resize(mipLevels);
    for (uint32_t mip = 0; mip < mipLevels; ++mip)
    {
        D3D11_RENDER_TARGET_VIEW_DESC rd = {};
        rd.Format = td.Format;
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        rd.Texture2D.MipSlice = mip;
        if (FAILED(D3D11(device)->CreateRenderTargetView(texture.Get(), &rd, &rtvs[mip])))
            return false;
    }
    return true;
}

bool EnvironmentLighting::CreateBRDFLut(Rhi::Device& device)
{
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = 128;
    td.Height = 128;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(D3D11(device)->CreateTexture2D(&td, nullptr, &m_brdfLutTexture)) ||
        FAILED(D3D11(device)->CreateRenderTargetView(m_brdfLutTexture.Get(), nullptr, &m_brdfLutRTV)) ||
        FAILED(D3D11(device)->CreateShaderResourceView(m_brdfLutTexture.Get(), nullptr, &m_brdfLutSRV)))
        return false;
    return true;
}

void EnvironmentLighting::DrawFilter(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                                     uint32_t width, uint32_t height,
                                     ID3D11ShaderResourceView* source, const FilterCB& data)
{
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = {};
    vp.Width = static_cast<float>(width);
    vp.Height = static_cast<float>(height);
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
    m_cb.Update(ctx, data);
    m_cb.BindPS(ctx, 0);
    ctx->PSSetShaderResources(0, 1, &source);
    ctx->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
    m_quad.Draw(ctx, m_filterPerm);
    ID3D11ShaderResourceView* nullSRV = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSRV);
}

void EnvironmentLighting::QueueAverageReadback(Rhi::Device& device, ID3D11DeviceContext* ctx)
{
    if (!m_avgStaging[0])
    {
        D3D11_TEXTURE2D_DESC stageDesc = {};
        m_irradianceTexture->GetDesc(&stageDesc);
        stageDesc.Usage = D3D11_USAGE_STAGING;
        stageDesc.BindFlags = 0;
        stageDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        stageDesc.MiscFlags = 0;
        for (auto& staging : m_avgStaging)
            if (FAILED(D3D11(device)->CreateTexture2D(&stageDesc, nullptr, &staging)))
            {
                for (auto& s : m_avgStaging) s.Reset();
                return;
            }
    }

    // Round robin: when every slot is still unread, the oldest copy is replaced.
    ctx->CopyResource(m_avgStaging[m_avgWriteIdx].Get(), m_irradianceTexture.Get());
    m_avgSlotSeq[m_avgWriteIdx] = m_avgNextSeq++;
    m_avgSlotScale[m_avgWriteIdx] = m_storageScale;
    m_avgWriteIdx = (m_avgWriteIdx + 1) % k_avgSlots;
}

void EnvironmentLighting::PollAverageIrradiance(ID3D11DeviceContext* ctx, bool wait)
{
    // Unread slots, newest first. When the newest copy is not finished yet an older
    // finished one is used, so a sky that changes every frame still updates.
    uint32_t order[k_avgSlots];
    uint32_t pending = 0;
    for (uint32_t i = 0; i < k_avgSlots; ++i)
        if (m_avgSlotSeq[i] > m_avgReadSeq)
            order[pending++] = i;
    std::sort(order, order + pending,
              [this](uint32_t a, uint32_t b) { return m_avgSlotSeq[a] > m_avgSlotSeq[b]; });

    for (uint32_t n = 0; n < pending; ++n)
    {
        const uint32_t slot = order[n];
        const UINT flags = (wait && n == 0) ? 0u : D3D11_MAP_FLAG_DO_NOT_WAIT;
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(ctx->Map(m_avgStaging[slot].Get(), 0, D3D11_MAP_READ, flags, &mapped)))
            continue;

        D3D11_TEXTURE2D_DESC desc = {};
        m_avgStaging[slot]->GetDesc(&desc);
        double sumR = 0.0, sumG = 0.0, sumB = 0.0, sumW = 0.0;
        const uint8_t* rows = static_cast<const uint8_t*>(mapped.pData);
        for (uint32_t y = 0; y < desc.Height; ++y)
        {
            const float lat = (0.5f - (static_cast<float>(y) + 0.5f) / static_cast<float>(desc.Height)) * DirectX::XM_PI;
            const double w = static_cast<double>(std::cos(lat));
            const auto* px = reinterpret_cast<const DirectX::PackedVector::HALF*>(rows + y * mapped.RowPitch);
            for (uint32_t x = 0; x < desc.Width; ++x)
            {
                const float r = DirectX::PackedVector::XMConvertHalfToFloat(px[x * 4 + 0]);
                const float g = DirectX::PackedVector::XMConvertHalfToFloat(px[x * 4 + 1]);
                const float b = DirectX::PackedVector::XMConvertHalfToFloat(px[x * 4 + 2]);
                if (std::isfinite(r) && std::isfinite(g) && std::isfinite(b))
                {
                    sumR += static_cast<double>((std::max)(0.0f, r)) * w;
                    sumG += static_cast<double>((std::max)(0.0f, g)) * w;
                    sumB += static_cast<double>((std::max)(0.0f, b)) * w;
                    sumW += w;
                }
            }
        }
        ctx->Unmap(m_avgStaging[slot].Get(), 0);

        const double inv = 1.0 / static_cast<double>(m_avgSlotScale[slot]);
        if (sumW > 0.0)
            m_averageIrradiance = { static_cast<float>(sumR / sumW * inv),
                                    static_cast<float>(sumG / sumW * inv),
                                    static_cast<float>(sumB / sumW * inv) };
        m_avgReadSeq = m_avgSlotSeq[slot]; // older slots are now stale too
        return;
    }
}

bool EnvironmentLighting::Build(Rhi::Device& device, ID3D11DeviceContext* ctx,
                                ID3D11ShaderResourceView* panorama, const Params& params)
{
    if (!ctx || !panorama)
    {
        Clear();
        return false;
    }

    constexpr uint32_t specWidth = 512;
    constexpr uint32_t specHeight = 256;
    constexpr uint32_t specMips = 9;
    if ((!m_irradianceTexture &&
         !CreateFilteredTarget(device, 64, 32, 1, m_irradianceTexture,
                               m_irradianceSRV, m_irradianceRTVs)) ||
        (!m_specularTexture &&
         !CreateFilteredTarget(device, specWidth, specHeight, specMips, m_specularTexture,
                               m_specularSRV, m_specularRTVs)))
    {
        Clear();
        return false;
    }

    ID3D11RenderTargetView* savedRTV = nullptr;
    ID3D11DepthStencilView* savedDSV = nullptr;
    D3D11_VIEWPORT savedVP = {};
    UINT viewportCount = 1;
    ctx->OMGetRenderTargets(1, &savedRTV, &savedDSV);
    ctx->RSGetViewports(&viewportCount, &savedVP);

    // The previous build's maps stay bound to the lit pass (t4 irradiance, t10
    // specular); unbind them before rendering into the same textures.
    ID3D11ShaderResourceView* nullSRV = nullptr;
    ctx->PSSetShaderResources(4, 1, &nullSRV);
    ctx->PSSetShaderResources(10, 1, &nullSRV);
    FilterIrradiance(ctx, panorama, m_irradianceRTVs[0].Get(), 64, 32, params);
    FilterSpecular(ctx, panorama, m_specularRTVs.data(), specWidth, specHeight, specMips, params);
    if (!m_brdfLutReady)
    {
        FilterCB brdfCB = {};
        brdfCB.mode = 2;
        brdfCB.sampleCount = 128;
        DrawFilter(ctx, m_brdfLutRTV.Get(), 128, 128, nullptr, brdfCB);
        m_brdfLutReady = true;
    }

    ctx->OMSetRenderTargets(1, &savedRTV, savedDSV);
    if (viewportCount > 0) ctx->RSSetViewports(1, &savedVP);
    if (savedRTV) savedRTV->Release();
    if (savedDSV) savedDSV->Release();
    m_storageScale = (std::max)(params.storageScale, 1e-12f);
    QueueAverageReadback(device, ctx);
    SE_LOG_INFO("EnvironmentLighting: generated irradiance, GGX specular, and BRDF LUT");
    return true;
}

void EnvironmentLighting::FilterIrradiance(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* source,
                                           ID3D11RenderTargetView* rtv, uint32_t width, uint32_t height,
                                           const Params& params)
{
    FilterCB cb = MakeCB(params, 1.0f);
    cb.mode = 1;
    DrawFilter(ctx, rtv, width, height, source, cb);
}

void EnvironmentLighting::FilterSpecular(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* source,
                                         const Microsoft::WRL::ComPtr<ID3D11RenderTargetView>* mipRTVs,
                                         uint32_t width, uint32_t height, uint32_t mipCount,
                                         const Params& params)
{
    D3D11_SHADER_RESOURCE_VIEW_DESC sourceDesc = {};
    source->GetDesc(&sourceDesc);
    const float sourceMips = static_cast<float>((std::max)(1u, sourceDesc.Texture2D.MipLevels));
    FilterCB cb = MakeCB(params, sourceMips);
    for (uint32_t mip = 0; mip < mipCount; ++mip)
    {
        const uint32_t mw = (std::max)(1u, width >> mip);
        const uint32_t mh = (std::max)(1u, height >> mip);
        cb.roughness = mipCount > 1
            ? static_cast<float>(mip) / static_cast<float>(mipCount - 1) : 0.0f;
        cb.sampleCount = mip == 0 ? 1 : 128;
        cb.outputWidth = static_cast<float>(mw);
        DrawFilter(ctx, mipRTVs[mip].Get(), mw, mh, source, cb);
    }
}

void EnvironmentLighting::Clear()
{
    m_irradianceRTVs.clear();
    m_irradianceSRV.Reset();
    m_irradianceTexture.Reset();
    m_specularRTVs.clear();
    m_specularSRV.Reset();
    m_specularTexture.Reset();
    for (uint32_t i = 0; i < k_avgSlots; ++i)
    {
        m_avgStaging[i].Reset();
        m_avgSlotSeq[i] = 0;
    }
    m_avgWriteIdx = 0;
    m_avgNextSeq = 1;
    m_avgReadSeq = 0;
    m_averageIrradiance = { 0.0f, 0.0f, 0.0f };
}

} // namespace SE
