#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <cstdint>
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/Frustum.h"
#include "Engine/Renderer/LightEnvironment.h"
#include "Engine/Renderer/ShaderLibrary.h"
#include "Engine/Renderer/ShadowBatcher.h"
#include "Engine/Renderer/ShadowMaterial.h"
#include "Engine/Renderer/SpotLight.h"

namespace SE {

// Unified Reversed-Z depth shadow atlas for all local lights (spot + up to 8 point lights).
// Replaces per-light R32_FLOAT point cubemaps and standalone spot shadow maps with a single
// hardware-PCF Texture2D depth atlas, camera-frustum culling, priority tile allocation, and
// static per-tile caching (0 draws on idle frames).
class LocalShadowAtlas
{
public:
    static constexpr uint32_t k_defaultResolution = 2048;
    static constexpr uint32_t k_maxTiles          = 64; // up to 8 spot + up to 8 point lights x 6 faces

    bool Init(Rhi::Device& device, ShaderLibrary& shaders, uint32_t resolution = k_defaultResolution);
    void Shutdown();

    // Clears cached tile signatures (call when a new scene loads).
    void InvalidateCache();
    // Clears per-frame tile assignments (call when local shadows are skipped).
    void ResetFrameState();

    // Allocates tiles for active shadow-casting local lights, renders dirty or dynamic tiles
    // into the Reversed-Z depth atlas, and uploads the tile table SRV.
    // cameraFrustum: optional view frustum for culling off-screen point lights (nullptr = keep all).
    // Returns the number of DrawIndexedInstanced calls issued.
    uint32_t Render(ID3D11DeviceContext* ctx,
                    ShadowBatcher& batcher,
                    const ShadowCasterList& casters,
                    const LightEnvironment& lights,
                    const bool lightCastsShadow[8],
                    float pointShadowBias,
                    const SpotLight* spotLights,
                    int spotCount,
                    const Frustum* cameraFrustum,
                    DirectX::XMFLOAT3 cameraPos);

    // Binds atlas depth SRV (t5), tile StructuredBuffer SRV (t6), and Reversed-Z comparison
    // sampler (s2) for the lit forward pass.
    void BindForLitPass(ID3D11DeviceContext* ctx);
    void Unbind(ID3D11DeviceContext* ctx);

    // True if at least one enabled point light or spot light wants a shadow this frame.
    static bool HasAnyCaster(const LightEnvironment& lights, const bool lightCastsShadow[8],
                             const SpotLight* spotLights, int spotCount);

    // Left-handed view matrix for one cube face from pos (D3D11 TextureCube face order:
    // 0=+X, 1=-X, 2=+Y, 3=-Y, 4=+Z, 5=-Z).
    static DirectX::XMMATRIX FaceView(DirectX::XMFLOAT3 pos, int face);

    const int*               GetPointShadowTiles() const { return m_pointShadowTiles; }
    const int*               GetSpotShadowTiles() const { return m_spotShadowTiles; }
    DirectX::XMFLOAT4        GetSpotTileUVRect(int index = 0) const
    {
        return (index >= 0 && index < SpotLight::k_maxSpotLights) ? m_spotTileUVRects[index] : DirectX::XMFLOAT4{};
    }
    DirectX::XMMATRIX        GetSpotViewProj(int index = 0) const
    {
        return (index >= 0 && index < SpotLight::k_maxSpotLights) ? m_spotViewProjs[index] : DirectX::XMMatrixIdentity();
    }
    ID3D11ShaderResourceView* GetAtlasSRV() const { return m_atlasSRV.Get(); }
    ID3D11SamplerState*      GetComparisonSampler() const { return m_cmpSampler.Get(); }
    uint32_t                 GetLastRenderedTiles() const { return m_lastRenderedTiles; }
    uint32_t                 GetLastCachedTiles() const { return m_lastCachedTiles; }

private:
    struct ShadowCBData
    {
        DirectX::XMFLOAT4X4 viewProj;
    };

    // Mirrors Basic.hlsl LocalShadowTile (t6 StructuredBuffer).
    struct TileGPU
    {
        DirectX::XMFLOAT4X4 viewProj;   // Reversed-Z light view-projection
        DirectX::XMFLOAT4   uvRect;     // xy = offset, zw = scale in [0, 1] atlas
        DirectX::XMFLOAT4   clampedUv;  // xy = min UV, zw = max UV (inset 0.5 texel)
        DirectX::XMFLOAT4   biasParams; // x = normalBiasPerDist, y = depthBias, z = invAtlasRes, w = 0
    };
    static_assert(sizeof(TileGPU) == 112, "LocalShadowAtlas::TileGPU must match Basic.hlsl LocalShadowTile");

    // Per-pixel-region cache signature keyed by (x, y, size) inside the atlas.
    struct CachedTile
    {
        uint32_t x = 0, y = 0, size = 0;
        uint64_t lightHash  = 0;
        uint64_t staticHash = 0;
        bool     hadDynamic = false;
        bool     valid      = false;
    };

    void ClearTileDepth(ID3D11DeviceContext* ctx, uint32_t x, uint32_t y, uint32_t size);
    bool IsTileCachedAndClean(uint32_t x, uint32_t y, uint32_t size,
                              uint64_t lightHash, uint64_t staticHash,
                              bool hasDynamic);
    void RecordTileCache(uint32_t x, uint32_t y, uint32_t size,
                         uint64_t lightHash, uint64_t staticHash,
                         bool hasDynamic);
    void InvalidateOverlappingCache(uint32_t x, uint32_t y, uint32_t size);

    uint32_t m_resolution = k_defaultResolution;

    Microsoft::WRL::ComPtr<ID3D11Texture2D>           m_atlasTex;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView>    m_dsv;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>  m_atlasSRV;
    Microsoft::WRL::ComPtr<ID3D11SamplerState>        m_cmpSampler;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState>     m_opaqueRS;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState>     m_cutoutRS;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState>     m_clearRS;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState>   m_reversedZDS;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState>   m_clearDS;

    Microsoft::WRL::ComPtr<ID3D11Buffer>              m_tileBuffer;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>  m_tileSRV;

    const ShaderPermutation*     m_opaquePerm = nullptr;
    const ShaderPermutation*     m_cutoutPerm = nullptr;
    const ShaderPermutation*     m_clearPerm  = nullptr;
    ConstantBuffer<ShadowCBData> m_cb;

    int               m_pointShadowTiles[8 * 6] = {};
    int               m_spotShadowTiles[SpotLight::k_maxSpotLights] = { -1, -1, -1, -1, -1, -1, -1, -1 };
    DirectX::XMFLOAT4 m_spotTileUVRects[SpotLight::k_maxSpotLights] = {};
    DirectX::XMMATRIX m_spotViewProjs[SpotLight::k_maxSpotLights]   = {};
    uint32_t          m_lastRenderedTiles  = 0;
    uint32_t          m_lastCachedTiles    = 0;

    // Cache entries for every currently live tile footprint in the atlas.
    std::vector<CachedTile> m_cache;
    TileGPU                 m_tilesCPU[k_maxTiles] = {};
};

} // namespace SE
