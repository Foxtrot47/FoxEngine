#include "Engine/Renderer/LightEnvironment.h"
#include <cmath>

namespace SE {

void LightEnvironment::Bind(Rhi::Device& device, Rhi::Bindings& bindings, DirectX::XMFLOAT3 cameraPos,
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
    bindings.Constants(1, device.Constants(lc));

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
    bindings.Constants(2, device.Constants(pl));
}

} // namespace SE
