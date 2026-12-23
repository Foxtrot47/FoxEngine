#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>
#include <DirectXMath.h>
#include "Engine/Renderer/ConstantBuffer.h"

namespace SE {

class LightEnvironment
{
public:
    struct PointLight
    {
        DirectX::XMFLOAT3 position = { 0.0f, 2.0f, 0.0f };
        DirectX::XMFLOAT3 color    = { 1.0f, 1.0f, 1.0f };
        float             radius   = 10.0f;
        bool              enabled  = true; // disabled lights contribute nothing
    };

    // Directional light
    bool  sunEnabled      = true;
    float elevDeg         = 40.0f;
    float azimDeg         = 30.0f;
    float lightIntensity  = 3.0f;   // multiplier on lightColor
    float iblIntensity    = 1.0f;   // multiplier on IBL diffuse + specular
    float diffuseIBLSaturation = 0.0f; // color transfer from the panorama into diffuse ambient
    float debugLightMode  = 0.0f;   // 0=normal, 1=force lit, 2=NdotL, 3=roughness
    float lightColor[3]   = { 1.0f, 0.95f, 0.85f };

    // Point lights
    int        numLights = 0;
    PointLight lights[8];

    bool Init(Rhi::Device& device);

    // Fill and bind LightCB (b1, PS and VS: billboards face CameraPos) + PointLightCB
    // (b2, PS). extraLights (actor lights) follow lights[] in the slots left of the
    // shader's 8; pointShadowTiles[i*6 + face] is the tile index in LocalShadowAtlas (-1 = unshadowed).
    void Bind(ID3D11DeviceContext* ctx, DirectX::XMFLOAT3 cameraPos,
              DirectX::XMMATRIX lightViewProj = DirectX::XMMatrixIdentity(),
              const PointLight* extraLights = nullptr, int extraCount = 0,
              const int pointShadowTiles[48] = nullptr,
              const DirectX::XMFLOAT3* overrideDir = nullptr,
              const DirectX::XMFLOAT3* overrideColor = nullptr);

private:
    struct LightCBData
    {
        DirectX::XMFLOAT3 lightDir;    float iblIntensity;
        DirectX::XMFLOAT3 lightColor;  float diffuseIBLSaturation;
        DirectX::XMFLOAT3 cameraPos;   float debugLightMode;
        DirectX::XMFLOAT4X4 lightViewProj;
    };
    struct PointEntryData
    {
        DirectX::XMFLOAT3 pos; float radius;
        DirectX::XMFLOAT3 color; float _pad;
        int shadowTiles[6];
        int _pad2[2];
    };
    struct PointLightCBData { PointEntryData lights[8]; int num; int _pad[3]; };

    ConstantBuffer<LightCBData>     m_lightCB;
    ConstantBuffer<PointLightCBData> m_pointLightCB;
};

} // namespace SE
