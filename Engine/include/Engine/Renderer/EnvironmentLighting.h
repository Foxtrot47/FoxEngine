#pragma once
#include "Engine/RHI/D3D11Interop.h"

#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <vector>
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/FullscreenQuad.h"
#include "Engine/Renderer/ShaderLibrary.h"

namespace SE {

struct EnvironmentParams
{
    float intensity       = 1.0f; // linear radiance scale
    float rotationDegrees = 0.0f; // yaw about +Y
    // How much the panorama is already scaled relative to true radiance (a
    // procedural sky rendered pre-exposed); the maps keep it, consumers decode
    // with 1 / GetStorageScale(). Not applied while filtering.
    float storageScale    = 1.0f;
};

// Image-based lighting maps derived from an equirectangular HDR panorama: diffuse
// irradiance (64x32, exact cosine convolution), GGX-prefiltered specular (512x256,
// 9 mips, filtered importance sampling) and the split-sum BRDF LUT.
class EnvironmentLighting
{
public:
    // Applied to the panorama while filtering; SkyboxRenderer applies the same values
    // so the visible sky and the lighting it produces always match.
    using Params = EnvironmentParams;

    bool Init(Rhi::Device& device, ShaderLibrary& shaders);
    bool Build(Rhi::Device& device, ID3D11DeviceContext* ctx,
               ID3D11ShaderResourceView* panorama, const Params& params = {});
    void Clear();

    ID3D11ShaderResourceView* GetIrradianceSRV() const { return m_irradianceSRV.Get(); }
    ID3D11ShaderResourceView* GetSpecularSRV() const { return m_specularSRV.Get(); }
    ID3D11ShaderResourceView* GetBRDFLutSRV() const { return m_brdfLutSRV.Get(); }
    float GetStorageScale() const { return m_storageScale; }

    // Mean of the irradiance map over the sphere (irradiance / PI, the radiance a
    // white Lambertian surface reflects on average), in true radiance (storage scale
    // removed). Each Build queues a GPU copy; PollAverageIrradiance picks up the
    // newest finished one. Black when no environment is built.
    float GetAverageIrradianceLuminance() const
    {
        return 0.2126f * m_averageIrradiance.x + 0.7152f * m_averageIrradiance.y +
               0.0722f * m_averageIrradiance.z;
    }
    // Reads the newest finished average-irradiance copy without stalling; with
    // wait, blocks on the newest queued copy (level load). Call once per frame.
    void PollAverageIrradiance(ID3D11DeviceContext* ctx, bool wait = false);

    // GGX-prefilters an equirectangular source into mipRTVs[0..mipCount-1] of a
    // width x height target (mip m at roughness m / (mipCount - 1); mip 0 is the
    // source box-filtered to the target size). Leaves the last mip bound; callers
    // restore their own render targets.
    void FilterSpecular(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* source,
                        const Microsoft::WRL::ComPtr<ID3D11RenderTargetView>* mipRTVs,
                        uint32_t width, uint32_t height, uint32_t mipCount,
                        const Params& params = {});
    // Diffuse irradiance / PI of an equirectangular source (needs a mip chain down to
    // <= 128 texels wide for speed) into a width x height equirect target.
    void FilterIrradiance(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* source,
                          ID3D11RenderTargetView* rtv, uint32_t width, uint32_t height,
                          const Params& params = {});

private:
    struct FilterCB
    {
        float roughness = 0.0f;
        int mode = 0;
        int sampleCount = 64;
        float sourceMipCount = 1.0f;
        float rotationCos = 1.0f;
        float rotationSin = 0.0f;
        float intensity = 1.0f;
        float outputWidth = 1.0f;
    };
    static_assert(sizeof(FilterCB) == 32, "FilterCB must match EnvironmentFilter.hlsl");

    static FilterCB MakeCB(const Params& params, float sourceMips);
    bool CreateFilteredTarget(Rhi::Device& device, uint32_t width, uint32_t height,
                              uint32_t mipLevels,
                              Microsoft::WRL::ComPtr<ID3D11Texture2D>& texture,
                              Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& srv,
                              std::vector<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>>& rtvs);
    bool CreateBRDFLut(Rhi::Device& device);
    void DrawFilter(ID3D11DeviceContext* ctx, ID3D11RenderTargetView* rtv,
                    uint32_t width, uint32_t height,
                    ID3D11ShaderResourceView* source, const FilterCB& data);
    void QueueAverageReadback(Rhi::Device& device, ID3D11DeviceContext* ctx);

    const ShaderPermutation* m_filterPerm = nullptr;
    FullscreenQuad m_quad;
    ConstantBuffer<FilterCB> m_cb;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
    bool m_brdfLutReady = false;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_irradianceTexture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_irradianceSRV;
    std::vector<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>> m_irradianceRTVs;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_specularTexture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_specularSRV;
    std::vector<Microsoft::WRL::ComPtr<ID3D11RenderTargetView>> m_specularRTVs;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_brdfLutTexture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_brdfLutSRV;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_brdfLutRTV;
    // Average-irradiance readback ring; a slot holds a copy while its sequence
    // number is newer than m_avgReadSeq.
    static constexpr uint32_t k_avgSlots = 3;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_avgStaging[k_avgSlots];
    uint64_t m_avgSlotSeq[k_avgSlots] = {};
    float    m_avgSlotScale[k_avgSlots] = { 1.0f, 1.0f, 1.0f };
    uint64_t m_avgNextSeq = 1;
    uint64_t m_avgReadSeq = 0;
    uint32_t m_avgWriteIdx = 0;
    DirectX::XMFLOAT3 m_averageIrradiance = { 0.0f, 0.0f, 0.0f };
    float m_storageScale = 1.0f;
};

} // namespace SE
