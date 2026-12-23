#pragma once
#include "Engine/RHI/D3D11Interop.h"

#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/FullscreenQuad.h"
#include "Engine/Renderer/RenderTarget.h"
#include "Engine/Renderer/ShaderLibrary.h"

namespace SE {

// Physically-based procedural sky (Rayleigh + Mie + Ozone scattering and night
// airglow) rendered into an equirectangular HDR target with a full mip chain for
// SkyboxRenderer and EnvironmentLighting. Sun/moon discs and the starfield /
// Milky Way are not baked into this texture (too low-resolution for crisp
// sub-degree discs or pinpoint stars); SkyboxRenderer composites them directly in
// Skybox.hlsl from Engine/Textures/Sky/{Sun,Moon,StarsMilkyWay}.jpg.
class ProceduralSky
{
public:
    static constexpr uint32_t k_width  = 1024;
    static constexpr uint32_t k_height = 512;
    static constexpr uint32_t k_msLutSize = 32;
    // Full moon irradiance above the atmosphere: 0.32 lux (about 0.25 lux on the ground
    // with the moon high) in engine light units (sun intensity 2.6 = 100,000 lux).
    // Independent of a level's sun intensity. Night radiance this low fits the HDR
    // targets because the scene is rendered pre-exposed (ToneMap::BeginFrame).
    static constexpr float k_moonIrradiance = 0.32f * 2.6f / 100000.0f;
    // Its solid angle (0.26 deg radius): the disc's true luminance is irradiance / this.
    static constexpr float k_moonSolidAngle = 6.4e-5f;

    bool Init(Rhi::Device& device, ShaderLibrary& shaders);

    // Re-renders the equirectangular HDR sky (rebuilding the multiple-scattering
    // LUT first when turbidity changed) and regenerates its mip chain. Restores the
    // previously bound render target and viewport on return. sunPower is the
    // directional light's intensity and moonIrradiance the moon's (both already
    // multiplied by the storage scale the texture is rendered at).
    void Render(ID3D11DeviceContext* ctx,
                const DirectX::XMFLOAT3& sunDir,
                float turbidity,
                float sunPower,
                float moonIrradiance,
                float starStrength = 1.0f);

    // Computes the moon direction corresponding to a given sun direction
    // (opposite the sun with a slight azimuth offset so it rises as the sun sets).
    static DirectX::XMFLOAT3 ComputeMoonDirection(const DirectX::XMFLOAT3& sunDir);

    // CPU-side atmospheric transmittance T(sunDir) matching ProceduralSky.hlsl
    // so directional sun light colour & intensity redden naturally at sunset.
    static DirectX::XMFLOAT3 ComputeSunTransmittance(const DirectX::XMFLOAT3& sunDir,
                                                     float turbidity = 1.0f);

    ID3D11ShaderResourceView* GetSRV() const { return m_target.GetSRV(); }

private:
    struct CBData
    {
        DirectX::XMFLOAT3 sunDir;
        float             turbidity;

        DirectX::XMFLOAT3 moonDir;
        float             starStrength;

        DirectX::XMFLOAT3 groundAlbedo;
        float             sunPower;

        float             moonIrradiance; // directional moon light (storage-scaled)
        float             _pad[3];
    };
    static_assert(sizeof(CBData) == 64, "ProceduralSky::CBData must match ProceduralSky.hlsl");

    const ShaderPermutation* m_perm = nullptr;
    const ShaderPermutation* m_msPerm = nullptr; // FOX_SKY_MS_LUT=1
    ConstantBuffer<CBData>   m_cb;
    FullscreenQuad           m_quad;
    RenderTarget             m_target;
    RenderTarget             m_msLut;   // 32x32 multiple-scattering transfer (RGBA32F)
    float                    m_msLutTurbidity = -1.0f; // turbidity m_msLut was built for
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
};

} // namespace SE
