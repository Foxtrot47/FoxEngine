#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>
#include <DirectXMath.h>
#include <cstdint>
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/ShaderLibrary.h"

namespace SE {

// Spot light parameters and lit-pass cbuffer (b5, up to k_maxSpotLights active lights).
// Shadow tiles are rendered inside the unified Reversed-Z LocalShadowAtlas.
class SpotLight
{
public:
    static constexpr int k_maxSpotLights = 8;

    bool Init(Rhi::Device& device);

    // Bind up to k_maxSpotLights active spot lights to cbuffer (b5).
    void BindMany(ID3D11DeviceContext* ctx, const SpotLight* lights,
                  const int* shadowTileIndices, int count);

    // Public parameters (tweak via ImGui)
    bool  enabled     = false;
    DirectX::XMFLOAT3 position  = { 0.0f, 10.0f, 0.0f };
    DirectX::XMFLOAT3 direction = { 0.0f, -1.0f, 0.0f }; // normalized
    DirectX::XMFLOAT3 color     = { 1.0f, 1.0f, 1.0f };
    float range       = 50.0f;
    float innerAngle  = 20.0f;  // degrees — full-intensity cone
    float outerAngle  = 35.0f;  // degrees — falloff to zero
    float intensity   = 5.0f;
    float volumetricIntensity = 1.0f;
    float shadowBias  = 0.0005f;

private:
    struct SpotLightEntryData
    {
        DirectX::XMFLOAT3   position;   float range;
        DirectX::XMFLOAT3   direction;  float outerCos;
        DirectX::XMFLOAT3   color;      float innerCos;
        float shadowBias; int shadowTile; float _pad[2];
    };
    struct SpotLightCBData
    {
        SpotLightEntryData  lights[k_maxSpotLights];
        int                 numSpotLights;
        DirectX::XMFLOAT3   _pad;
    };
    static_assert(sizeof(SpotLightCBData) == 528, "SpotLightCBData must match Basic.hlsl SpotLightCB");

    ConstantBuffer<SpotLightCBData> m_lightCB;
};

} // namespace SE
