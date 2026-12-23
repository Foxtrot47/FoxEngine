#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <cstdint>
#include <vector>
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

class EnvironmentLighting;

inline constexpr uint32_t k_maxReflectionProbes = 8;

// Box-projected reflection probes. Each probe captures the scene into a 128^2 HDR
// cube, which is resampled to a 256x128 equirect, convolved into a 64x32 diffuse
// irradiance slice (t8) and GGX-prefiltered into a 256x128x8 specular slice (t28).
// Basic.hlsl blends both over the global IBL by probe weight (ReflectionProbeCB b9).
class ReflectionProbes
{
public:
    struct Probe
    {
        DirectX::XMFLOAT3 position = { 0.0f, 0.0f, 0.0f };
        DirectX::XMFLOAT3 extents  = { 1.0f, 1.0f, 1.0f }; // half extents of the influence box
        float             blendDistance = 5.0f;
    };

    static constexpr uint32_t k_faceSize   = 128;
    static constexpr uint32_t k_width      = 256;
    static constexpr uint32_t k_height     = 128;
    static constexpr uint32_t k_mipCount   = 8;
    static constexpr uint32_t k_irradWidth = 64;
    static constexpr uint32_t k_irradHeight = 32;

    bool Init(Rhi::Device& device);

    // Replaces the probe set; only the first k_maxReflectionProbes are kept (warns).
    void SetProbes(const std::vector<Probe>& probes);
    uint32_t     GetCount() const { return static_cast<uint32_t>(m_probes.size()); }
    const Probe& GetProbe(uint32_t index) const { return m_probes[index]; }

    // Binds cube face (0=+X, 1=-X, 2=+Y, 3=-Y, 4=+Z, 5=-Z, LocalShadowAtlas::FaceView
    // order) with the shared depth buffer, both cleared, and a k_faceSize viewport.
    void BeginFace(ID3D11DeviceContext* ctx, int face);
    // Converts the captured cube to equirect and prefilters it into slice `probe`.
    // Outside render passes.
    void ResolveProbe(Rhi::Device& device, uint32_t probe, EnvironmentLighting& environment);

    // ReflectionProbeCB (b9) + probe array (t28). withProbes = false binds a zero
    // probe count, so capture passes sample only the global environment.
    // radianceScale multiplies the captured probes (sky brightness now / at capture).
    void Bind(ID3D11DeviceContext* ctx, bool withProbes, float radianceScale = 1.0f);

private:
    // Mirrors Basic.hlsl ReflectionProbeCB (b9).
    struct ProbeCBData
    {
        DirectX::XMFLOAT4 center[k_maxReflectionProbes];
        DirectX::XMFLOAT4 extents[k_maxReflectionProbes]; // xyz half extents, w blendDistance
        DirectX::XMFLOAT4 info;                           // x count, y mip count, z radiance scale
    };
    static_assert(sizeof(ProbeCBData) == 272, "ProbeCBData must match Basic.hlsl ReflectionProbeCB");

    std::vector<Probe> m_probes;

    Rhi::TexturePtr m_cube;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_cubeRTV[6];
    RenderTarget    m_depth;      // its depth is shared by the faces, cleared per face
    RenderTarget    m_equirectRT; // k_width x k_height, full mip chain (filter source)

    // One layer per probe.
    Rhi::TexturePtr           m_specular;
    Rhi::TexturePtr           m_irradiance;
    bool                      m_arraysReadable = false; // brought into State::ShaderRead
    ID3D11ShaderResourceView* m_specularSRV   = nullptr; // of m_specular, which keeps it
    ID3D11ShaderResourceView* m_irradianceSRV = nullptr;

    Rhi::PipelinePtr            m_toEquirect;
    Rhi::SamplerPtr             m_linearClamp;
    ConstantBuffer<ProbeCBData> m_cb;
};

} // namespace SE
