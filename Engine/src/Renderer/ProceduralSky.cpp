#include "Engine/Renderer/ProceduralSky.h"
#include "Engine/Renderer/Fullscreen.h"
#include <algorithm>
#include <cmath>

namespace SE {

bool ProceduralSky::Init(Rhi::Device& device)
{
    const char* shader = "Engine/Shaders/ProceduralSky.hlsl";
    m_sky = CreateFullscreenPipeline(device, shader, {}, Rhi::Format::RGBA16_Float);
    m_multipleScattering = CreateFullscreenPipeline(device, shader, { { "FOX_SKY_MS_LUT", "1" } }, Rhi::Format::RGBA32_Float);
    m_sampler = device.CreateSampler({ Rhi::Filter::Linear, Rhi::Filter::Linear, Rhi::AddressMode::Clamp,
                                             Rhi::AddressMode::Clamp });
    m_msLutTurbidity = -1.0f;
    return m_sky && m_multipleScattering && m_sampler &&
           m_target.Init(device, k_width, k_height, Rhi::Format::RGBA16_Float, /*withDepth=*/false, /*generateMips=*/true) &&
           m_msLut.Init(device, k_msLutSize, k_msLutSize, Rhi::Format::RGBA32_Float);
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

void ProceduralSky::Render(Rhi::Device& device,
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

    Rhi::CommandList& commands = device.Commands();
    const Rhi::BufferSlice constants = device.Constants(cb);
    // The multiple-scattering LUT depends only on turbidity (ground albedo is constant), so
    // sun steps reuse it.
    if (cb.turbidity != m_msLutTurbidity)
    {
        DrawFullscreen(commands, m_multipleScattering, m_msLut, Rhi::Bindings().Constants(0, constants));
        m_msLutTurbidity = cb.turbidity;
    }
    m_msLut.To(commands, Rhi::State::ShaderRead);
    // The sky itself; sun and moon discs are drawn separately, in screen space, by SkyboxRenderer.
    DrawFullscreen(commands, m_sky, m_target,
                   Rhi::Bindings().Constants(0, constants).Texture(0, m_msLut.GetTexture()).Sampler(0, m_sampler));
    m_target.GenerateMips(commands);
}

} // namespace SE
