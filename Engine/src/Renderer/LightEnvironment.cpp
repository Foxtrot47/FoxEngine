#include "Engine/Renderer/LightEnvironment.h"
#include "Engine/RHI/D3D11Interop.h"
#include <cmath>

namespace SE {

bool LightEnvironment::Init(Rhi::Device& device)
{
    if (!m_lightCB.Create(device))      return false;
    if (!m_pointLightCB.Create(device)) return false;
    return true;
}

void LightEnvironment::Bind(ID3D11DeviceContext* ctx, DirectX::XMFLOAT3 cameraPos,
                            DirectX::XMMATRIX lightViewProj,
                            const PointLight* extraLights, int extraCount,
                            const int pointShadowTiles[48],
                            const DirectX::XMFLOAT3* overrideDir,
                            const DirectX::XMFLOAT3* overrideColor)
{
    using namespace DirectX;

    LightCBData lc;
    if (overrideDir)
    {
        lc.lightDir = *overrideDir;
    }
    else
    {
        const float er = XMConvertToRadians(elevDeg);
        const float ar = XMConvertToRadians(azimDeg);
        lc.lightDir = { cosf(er) * sinf(ar), sinf(er), cosf(er) * cosf(ar) };
    }
    lc.iblIntensity  = iblIntensity;
    if (overrideColor)
    {
        lc.lightColor = *overrideColor;
    }
    else
    {
        const float sunScale = sunEnabled ? lightIntensity : 0.0f;
        lc.lightColor = { lightColor[0] * sunScale,
                          lightColor[1] * sunScale,
                          lightColor[2] * sunScale };
    }
    lc.diffuseIBLSaturation = diffuseIBLSaturation;
    lc.cameraPos     = cameraPos;
    lc.debugLightMode = debugLightMode;
    XMStoreFloat4x4(&lc.lightViewProj, lightViewProj);
    m_lightCB.Update(ctx, lc);
    m_lightCB.BindVS(ctx, 1);
    m_lightCB.BindPS(ctx, 1);

    PointLightCBData pl = {};
    auto add = [&pl](const PointLight& light, const int* tiles) {
        if (pl.num >= 8) return;
        PointEntryData& entry = pl.lights[pl.num++];
        entry.pos    = light.position;
        entry.radius = light.radius;
        entry.color  = light.enabled ? light.color : DirectX::XMFLOAT3{ 0.0f, 0.0f, 0.0f };
        for (int f = 0; f < 6; ++f)
            entry.shadowTiles[f] = tiles ? tiles[f] : -1;
    };
    for (int i = 0; i < numLights; ++i)
        add(lights[i], pointShadowTiles ? (pointShadowTiles + i * 6) : nullptr);
    for (int i = 0; i < extraCount; ++i)
        add(extraLights[i], nullptr);
    m_pointLightCB.Update(ctx, pl);
    m_pointLightCB.BindPS(ctx, 2);
}

} // namespace SE
