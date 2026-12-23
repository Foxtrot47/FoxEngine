#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <cstdint>
#include "Engine/Renderer/ShaderLibrary.h"
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/FullscreenQuad.h"
#include "Engine/Renderer/RenderTarget.h"

using Microsoft::WRL::ComPtr;

namespace SE {

// Single-scattering volumetric fog with directional (sun) light shafts / god rays.
// Ray-marches from the camera to the reconstructed scene depth, sampling the
// cascaded shadow map at each step to accumulate in-scattered sunlight, then
// composites the result into the HDR buffer (before bloom so shafts glow).
class VolumetricFog
{
public:
    bool Init(Rhi::Device& device, ShaderLibrary& shaders,
              uint32_t width, uint32_t height);
    void Resize(Rhi::Device& device, uint32_t width, uint32_t height);
    void Shutdown();

    // Ray-marches fog and composites it into hdrRT.
    //   depthSRV      – readable scene depth (R32_FLOAT view of the HDR depth)
    //   csmSRV        – cascade shadow-map array SRV
    //   csmSampler    – comparison sampler for the cascade array
    //   skySRV        – sky panorama used as low-frequency IBL for fog ambient
    //   cascadeVP[4]  – per-cascade light view-projection matrices
    //   splitFar[4]   – far view-space Z of cascades 0..3
    void Apply(ID3D11DeviceContext* ctx,
               RenderTarget& hdrRT,
               ID3D11ShaderResourceView* depthSRV,
               ID3D11ShaderResourceView* csmSRV,
               ID3D11SamplerState* csmSampler,
               ID3D11ShaderResourceView* skySRV,
               ID3D11ShaderResourceView* spotShadowSRV,
               ID3D11SamplerState* spotShadowSampler,
               DirectX::XMFLOAT4 spotAtlasRect,
               DirectX::XMMATRIX view,
               DirectX::XMMATRIX proj,
               DirectX::XMFLOAT3 cameraPos,
               DirectX::XMFLOAT3 lightDir,
               DirectX::XMFLOAT3 lightColor,
               DirectX::XMFLOAT3 spotPosition,
               DirectX::XMFLOAT3 spotDirection,
               DirectX::XMFLOAT3 spotColor,
               float spotRange,
               float spotInnerCos,
               float spotOuterCos,
               float spotShadowBias,
               float spotVolumetricIntensity,
               int spotEnabled,
               DirectX::XMMATRIX spotViewProj,
               const DirectX::XMMATRIX cascadeVP[4],
               const float splitFar[4], float deltaTime);

    bool  enabled          = true;
    float density          = 0.05f;   // extinction / scattering coefficient
    float anisotropy       = 0.4f;    // Henyey-Greenstein g (near-uniform scatter)
    float scatterIntensity = 0.15f;   // sun in-scatter strength (subtle shafts)
    int   steps            = 48;      // ray-march samples
    float maxDistance      = 140.0f;  // furthest march distance (world units)
    float ambientColor[3]  = { 0.66f, 0.68f, 0.70f }; // authored fog tint (grey)
    float ambientIntensity = 1.25f;   // ambient fog strength
    float heightFalloff    = 0.02f;   // exponential density falloff with height
    float heightBase       = 0.0f;    // world Y where full density begins
    float noiseStrength    = 0.22f;   // density variation amount
    float noiseScale       = 0.02f;   // world-space noise frequency
    float noiseSpeed       = 0.35f;   // animated drift speed
    float nearClearDistance = 0.0f;   // radius around camera kept fog-free (fog then ramps up to maxDistance)
    float distanceDensity   = 0.0f;   // extra density multiplier reached at maxDistance (aerial perspective)
    // Radiance of a white surface under the full sun (sun intensity / PI), set by the scene
    // each frame; the fog's sky ambient is measured against it.
    float referenceLuminance = 1.0f;
    // Set by the scene each frame: the in-scatter is written pre-exposed, and the sky
    // irradiance map is decoded by 1 / its storage scale.
    float preExposure = 1.0f;
    float envDecode   = 1.0f;

private:
    struct alignas(16) FogCBData
    {
        DirectX::XMFLOAT4X4 invViewProj;     // 64
        DirectX::XMFLOAT4X4 view;            // 64
        DirectX::XMFLOAT4X4 cascadeVP[4];    // 256
        DirectX::XMFLOAT4   cascadeSplits;   // 16 (x,y,z,w = far Z of cascades 0..3)
        DirectX::XMFLOAT3   cameraPos;   float density;          // 16
        DirectX::XMFLOAT3   lightDir;    float anisotropy;       // 16
        DirectX::XMFLOAT3   lightColor;  float stepCount;        // 16
        DirectX::XMFLOAT3   fogAmbient;  float ambientIntensity; // 16
        DirectX::XMFLOAT2   screenSize;  float maxDistance; float scatterIntensity; // 16
        float heightFalloff; float heightBase; float noiseStrength; float noiseScale; // 16
        float noiseTime; float nearClearDistance; float distanceDensity; float referenceLuminance; // 16
        DirectX::XMFLOAT4X4 spotViewProj;                                            // 64
        DirectX::XMFLOAT3 spotPosition; float spotRange;                             // 16
        DirectX::XMFLOAT3 spotDirection; float spotOuterCos;                         // 16
        DirectX::XMFLOAT3 spotColor; float spotInnerCos;                             // 16
        float spotShadowBias; float spotVolumetricIntensity; int spotEnabled; float _pad3; // 16
        DirectX::XMFLOAT4 spotAtlasRect;                                             // 16 (xy offset, zw scale)
        float preExposure; float envDecode; float _pad4[2];                          // 16
    };

    struct alignas(16) UpsampleCBData
    {
        DirectX::XMFLOAT2 lowResSize;
        DirectX::XMFLOAT2 invLowResSize;
    };

    RenderTarget               m_fogRT;   // half-res: RGB=in-scatter, A=transmittance
    const ShaderPermutation*   m_fogPerm      = nullptr;
    const ShaderPermutation*   m_upsamplePerm = nullptr;
    ConstantBuffer<FogCBData>  m_cb;
    ConstantBuffer<UpsampleCBData> m_upsampleCB;
    FullscreenQuad             m_quad;
    ComPtr<ID3D11SamplerState> m_pointSampler;
    ComPtr<ID3D11SamplerState> m_skySampler;
    ComPtr<ID3D11BlendState>   m_compositeBlend;
    uint32_t                   m_width  = 0;   // full output resolution
    uint32_t                   m_height = 0;
    uint32_t                   m_fogWidth  = 0; // half-res march resolution
    uint32_t                   m_fogHeight = 0;
    float                      m_noiseTime = 0.0f;
};

} // namespace SE
