#pragma once
#include <DirectXMath.h>
#include <array>
#include "Engine/RHI/D3D11Interop.h"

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

    bool Init(Rhi::Device& device);
    // An empty panorama clears the maps. Outside render passes, like every filter below.
    bool Build(Rhi::Device& device, const Rhi::TextureView& panorama, const Params& params = {});
    void Clear();

    // Null until built.
    const Rhi::TexturePtr& GetIrradiance() const { return m_irradiance; }
    const Rhi::TexturePtr& GetSpecular() const { return m_specular; }
    const Rhi::TexturePtr& GetBRDFLut() const { return m_brdfLut; }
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
    void PollAverageIrradiance(Rhi::Device& device, bool wait = false);

    // GGX-prefilters an equirectangular source into every mip of one layer of `target`
    // (mip m at roughness m / (mipCount - 1); mip 0 is the source box-filtered to the
    // target size). Replaces the layer and leaves it in State::ShaderRead.
    void FilterSpecular(Rhi::Device& device, const Rhi::TextureView& source, Rhi::Texture& target, uint32_t layer = 0,
                        const Params& params = {});
    // Diffuse irradiance / PI of an equirectangular source (needs a mip chain down to
    // <= 128 texels wide for speed) into one layer of a single-mip equirect target.
    void FilterIrradiance(Rhi::Device& device, const Rhi::TextureView& source, Rhi::Texture& target, uint32_t layer = 0,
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
    void DrawFilter(Rhi::Device& device, const Rhi::PipelinePtr& pipeline, const Rhi::TextureView& source,
                    const Rhi::TextureView& target, const FilterCB& data);
    void QueueAverageReadback(Rhi::Device& device);

    Rhi::PipelinePtr m_filter;
    Rhi::PipelinePtr m_brdfFilter; // the same shader for the LUT's format
    Rhi::SamplerPtr  m_sampler;
    Rhi::TexturePtr  m_irradiance;
    Rhi::TexturePtr  m_specular;
    Rhi::TexturePtr  m_brdfLut;

    // Copies of the irradiance map on their way back, oldest first. When all are waiting
    // for the GPU, the oldest is given up.
    struct AverageReadback
    {
        Rhi::ReadbackPtr data;
        float            storageScale = 1.0f;
    };
    std::array<AverageReadback, 3> m_readbacks;
    DirectX::XMFLOAT3 m_averageIrradiance = { 0.0f, 0.0f, 0.0f };
    float m_storageScale = 1.0f;
};

} // namespace SE
