#include "Engine/Renderer/ProceduralSky.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Core/Logger.h"
#include <algorithm>
#include <cmath>

namespace SE {

bool ProceduralSky::Init(Rhi::Device& device, ShaderLibrary& shaders)
{
    m_perm   = shaders.Get("Engine/Shaders/ProceduralSky.hlsl");
    m_msPerm = shaders.Get("Engine/Shaders/ProceduralSky.hlsl", { { "FOX_SKY_MS_LUT", "1" } });
    if (!m_perm || !m_msPerm)
    {
        SE_LOG_ERROR("ProceduralSky: ProceduralSky.hlsl failed");
        return false;
    }
    if (!m_cb.Create(device) || !m_quad.Init(device, shaders))
        return false;
    if (!m_target.Init(device, k_width, k_height, DXGI_FORMAT_R16G16B16A16_FLOAT,
                       /*withDepth=*/false, /*depthReadable=*/false, /*generateMips=*/true))
        return false;
    if (!m_msLut.Init(device, k_msLutSize, k_msLutSize, DXGI_FORMAT_R32G32B32A32_FLOAT))
        return false;
    m_msLutTurbidity = -1.0f;

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD   = D3D11_FLOAT32_MAX;
    return SUCCEEDED(D3D11(device)->CreateSamplerState(&sd, &m_sampler));
}

DirectX::XMFLOAT3 ProceduralSky::ComputeMoonDirection(const DirectX::XMFLOAT3& sunDir)
{
    using namespace DirectX;
    XMFLOAT3 sn;
    XMStoreFloat3(&sn, XMVector3Normalize(XMLoadFloat3(&sunDir)));

    const float offsetRad = XMConvertToRadians(18.0f);
    const float c = std::cos(offsetRad);
    const float si = std::sin(offsetRad);
    XMFLOAT3 rawMoon = {
        -(sn.x * c - sn.z * si),
        -sn.y,
        -(sn.x * si + sn.z * c)
    };
    XMFLOAT3 mn;
    XMStoreFloat3(&mn, XMVector3Normalize(XMLoadFloat3(&rawMoon)));
    return mn;
}

DirectX::XMFLOAT3 ProceduralSky::ComputeSunTransmittance(const DirectX::XMFLOAT3& sunDir,
                                                         float turbidity)
{
    constexpr float R_PLANET = 6360.0f;
    constexpr float R_ATMO   = 6460.0f;
    constexpr float H_RAYLEIGH = 8.0f;
    constexpr float H_MIE      = 1.2f;
    constexpr float betaR[3]   = { 5.802e-3f, 13.558e-3f, 33.100e-3f };
    constexpr float betaM[3]   = { 4.440e-3f,  4.440e-3f,  4.440e-3f };
    constexpr float betaO[3]   = { 0.650e-3f,  1.881e-3f,  0.085e-3f };

    const float len = std::sqrt(sunDir.x * sunDir.x + sunDir.y * sunDir.y + sunDir.z * sunDir.z);
    if (len < 1e-5f)
        return { 0.0f, 0.0f, 0.0f };
    const float dy = sunDir.y / len;
    if (dy < -0.03f)
        return { 0.0f, 0.0f, 0.0f };

    const float r0 = R_PLANET + 0.2f;
    const float b = r0 * dy;
    const float cAtmo = r0 * r0 - R_ATMO * R_ATMO;
    const float disc = b * b - cAtmo;
    if (disc < 0.0f)
        return { 1.0f, 1.0f, 1.0f };
    const float tMax = -b + std::sqrt(disc);

    const float mieScale = (std::max)(0.15f, turbidity);
    constexpr int kSteps = 6;
    // Quadratic sample spacing, matching OpticalDepthToSpace in ProceduralSky.hlsl.
    float odR = 0.0f, odM = 0.0f, odO = 0.0f, tPrev = 0.0f;
    for (int i = 0; i < kSteps; ++i)
    {
        const float s0 = (static_cast<float>(i) + 0.5f) / kSteps;
        const float s1 = (static_cast<float>(i) + 1.0f) / kSteps;
        const float t = tMax * s0 * s0;
        const float tNext = tMax * s1 * s1;
        const float dt = tNext - tPrev;
        tPrev = tNext;
        const float r = std::sqrt(r0 * r0 + 2.0f * r0 * dy * t + t * t);
        const float h = (std::max)(0.0f, r - R_PLANET);
        odR += std::exp(-h / H_RAYLEIGH) * dt;
        odM += std::exp(-h / H_MIE) * dt;
        odO += (std::max)(0.0f, 1.0f - std::abs(h - 25.0f) / 15.0f) * dt;
    }

    return {
        std::exp(-(betaR[0] * odR + betaM[0] * mieScale * odM + betaO[0] * odO)),
        std::exp(-(betaR[1] * odR + betaM[1] * mieScale * odM + betaO[1] * odO)),
        std::exp(-(betaR[2] * odR + betaM[2] * mieScale * odM + betaO[2] * odO))
    };
}

void ProceduralSky::Render(ID3D11DeviceContext* ctx,
                           const DirectX::XMFLOAT3& sunDir,
                           float turbidity,
                           float sunPower,
                           float moonIrradiance,
                           float starStrength)
{

    using namespace DirectX;
    XMFLOAT3 sn;
    XMStoreFloat3(&sn, XMVector3Normalize(XMLoadFloat3(&sunDir)));
    const XMFLOAT3 mn = ComputeMoonDirection(sn);

    CBData cb = {};
    cb.sunDir       = sn;
    cb.turbidity    = (std::max)(0.15f, turbidity);
    cb.moonDir      = mn;
    cb.starStrength = (std::max)(0.0f, starStrength);
    cb.groundAlbedo = { 0.08f, 0.085f, 0.09f };
    cb.sunPower       = (std::max)(0.0f, sunPower);
    cb.moonIrradiance = (std::max)(0.0f, moonIrradiance);

    ID3D11RenderTargetView* savedRTV = nullptr;
    ID3D11DepthStencilView* savedDSV = nullptr;
    D3D11_VIEWPORT savedVP = {};
    UINT vpCount = 1;
    ctx->OMGetRenderTargets(1, &savedRTV, &savedDSV);
    ctx->RSGetViewports(&vpCount, &savedVP);

    // Pass 1: multiple-scattering LUT. It depends only on turbidity (ground albedo
    // is constant), so sun steps reuse it.
    ID3D11ShaderResourceView* nullSRV = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSRV);
    if (cb.turbidity != m_msLutTurbidity)
    {
        m_cb.Update(ctx, cb);
        m_cb.BindPS(ctx, 0);
        m_msLut.Begin(ctx);
        m_quad.Draw(ctx, m_msPerm);
        m_msLut.End(ctx);
        m_msLutTurbidity = cb.turbidity;
    }

    ID3D11ShaderResourceView* lutSRV = m_msLut.GetSRV();
    ctx->PSSetShaderResources(0, 1, &lutSRV);
    ctx->PSSetSamplers(1, 1, m_sampler.GetAddressOf());

    // Pass 2: the sky itself; sun/moon discs are drawn separately, in screen
    // space, by SkyboxRenderer.
    m_target.Begin(ctx);
    m_cb.Update(ctx, cb);
    m_cb.BindPS(ctx, 0);
    m_quad.Draw(ctx, m_perm);
    m_target.End(ctx);
    m_target.GenerateMips(ctx);
    ctx->PSSetShaderResources(0, 1, &nullSRV);

    ctx->OMSetRenderTargets(1, &savedRTV, savedDSV);
    if (vpCount > 0) ctx->RSSetViewports(1, &savedVP);
    if (savedRTV) savedRTV->Release();
    if (savedDSV) savedDSV->Release();
}

} // namespace SE
