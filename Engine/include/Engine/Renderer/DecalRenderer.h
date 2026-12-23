#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <vector>
#include "Engine/Physics/AABB.h"
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/SamplerState.h"
#include "Engine/Renderer/ShaderLibrary.h"
#include "Engine/Renderer/Texture2D.h"

namespace SE {

// One projected box decal for a frame: the unit cube [-0.5, 0.5]^3 under `world`
// projects along its local -Y; texture u runs along local +X, v along local -Z.
struct DecalInstance
{
    DirectX::XMFLOAT4X4 world = {};
    const Texture2D*    albedo = nullptr; // sRGB colour, alpha = coverage; null = white
    const Texture2D*    normal = nullptr; // tangent-space RG; null = surface normal kept
    DirectX::XMFLOAT3   color = { 1.0f, 1.0f, 1.0f };
    float               opacity = 1.0f;
    float               roughness = 0.5f;
    float               metallic = 0.0f;
    float               normalStrength = 1.0f;
    float               angleFadeStart = 60.0f; // degrees from the decal's +Y
    float               angleFadeEnd = 80.0f;
    int                 sortOrder = 0;
    bool                affectAlbedo = true;
    bool                affectMaterial = true;
};

// Projected decals for the forward renderer. Basic.hlsl blends them into the
// surface's albedo, normal, roughness and metallic before lighting, so they are
// lit, shadowed and reflected like the surface itself. Each frame Prepare picks
// up to k_maxVisible decals (nearest the camera), sorts them by sortOrder and
// uploads them to t30; their textures are resampled into two Texture2DArrays
// (t31 albedo, t32 normal) of k_textureSize slices, rebuilt only when the set
// of textures changes. A draw shades only the decals whose world bounds touch
// its own (ForwardPipeline's per-draw TransformCB DecalMask bits).
class DecalRenderer
{
public:
    static constexpr uint32_t k_maxVisible  = 64;   // one bit each in DecalMask
    static constexpr uint32_t k_maxTextures = 32;   // distinct textures per array
    static constexpr uint32_t k_textureSize = 1024; // slice resolution (full mip chain)

    bool Init(Rhi::Device& device, ShaderLibrary& shaders);

    // Decals of this frame, for every view (main, planar, mirrors, probes).
    void Prepare(ID3D11DeviceContext* ctx, const std::vector<DecalInstance>& decals,
                 DirectX::XMFLOAT3 eye);

    uint32_t    GetCount() const { return m_count; }
    // World AABB of each uploaded decal, in upload (shading) order.
    const AABB* GetBounds() const { return m_bounds.data(); }
    ID3D11ShaderResourceView* GetDataSRV() const { return m_dataSRV.Get(); }
    ID3D11ShaderResourceView* GetAlbedoSRV() const { return m_albedoSRV.Get(); }
    ID3D11ShaderResourceView* GetNormalSRV() const { return m_normalSRV.Get(); }

private:
    // Basic.hlsl DecalData (t30).
    struct DecalGPU
    {
        DirectX::XMFLOAT4X4 worldToDecal; // world -> unit box
        DirectX::XMFLOAT3   axisX;  float angleFadeScale;   // world +u direction
        DirectX::XMFLOAT3   axisY;  float angleFadeBias;    // world projection up (+Y)
        DirectX::XMFLOAT3   axisZ;  float opacity;          // world +Z (v = -Z)
        DirectX::XMFLOAT3   color;  float roughness;
        float metallic; float normalStrength; int albedoSlice; int normalSlice;
        uint32_t flags; float pad[3];                       // 1 affect albedo, 2 affect material
    };
    static_assert(sizeof(DecalGPU) == 160, "DecalGPU must match Basic.hlsl DecalData");

    struct BlitCB
    {
        float sourceLod;
        float normalMap; // 1: output (rg, 0, 1) of a linear normal map
        float pad[2];
    };

    // A source texture of an array slice. Holding the view keeps it alive, so a
    // view pointer identifies its texture for as long as it is in a set.
    struct SliceSource
    {
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
        uint32_t width = 0;
        uint32_t height = 0;
    };
    // Resamples every source into one slice of a new array (srgb: albedo views).
    bool BuildArray(ID3D11DeviceContext* ctx, const std::vector<SliceSource>& sources, bool srgb,
                    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& outSRV);
    bool EnsureDataBuffer(Rhi::Device& device);

    const ShaderPermutation* m_blit = nullptr; // DecalBlit.hlsl
    SamplerState             m_linearClamp;
    ConstantBuffer<BlitCB>   m_blitCB;

    Microsoft::WRL::ComPtr<ID3D11Buffer>             m_dataBuffer;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_dataSRV;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_albedoSRV;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_normalSRV;
    std::vector<SliceSource> m_albedoSet; // slice order of m_albedoSRV
    std::vector<SliceSource> m_normalSet; // slice order of m_normalSRV

    uint32_t                          m_count = 0;
    std::array<AABB, k_maxVisible>    m_bounds = {};
    std::vector<uint32_t>             m_order;   // Prepare scratch
    std::vector<DecalGPU>             m_upload;  // Prepare scratch
};

} // namespace SE
