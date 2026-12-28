#pragma once
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <cstdint>
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/ShaderLibrary.h"
#include "Engine/Renderer/ShadowBatcher.h"
#include "Engine/Renderer/ShadowMaterial.h"

namespace SE {

// Cached sun shadow of the level's own meshes, used past the cascades. Two orthographic
// D16 maps drawn by the CSM's shaders from the real light direction: `Near` at the
// setting's texel size around the camera, `Wide` over the whole level. A map is redrawn
// only when the light, the level meshes or (Near) the camera have moved enough: one tile
// per frame into a back buffer that is swapped in when complete. Actors, vehicles and
// physics balls are not in it.
class FarSunShadow
{
public:
    bool Init(ID3D11Device* device, ShaderLibrary& shaders);

    // Drops both maps; the next Update draws them whole.
    void Reset();

    // Draws what is due and returns the draw calls issued. `toLight` points at the sun.
    uint32_t Update(ID3D11DeviceContext* ctx, ShadowBatcher& batcher, const ShadowCasterList& casters,
                    DirectX::XMFLOAT3 toLight, DirectX::XMFLOAT3 eye, float texelSize, uint32_t maxResolution);

    bool     IsActive() const { return m_maps[Wide].valid; }
    uint32_t GetWideResolution() const { return m_maps[Wide].resolution; }
    float    GetWideTexel() const { return m_maps[Wide].active.texelWorld; }

    // Near and wide depth at PS texSlot, texSlot + 1 and the constants at cbSlot
    // (FarSunShadow.hlsli); inactive maps bind null and are flagged off.
    void Bind(ID3D11DeviceContext* ctx, UINT texSlot, UINT cbSlot);
    void Unbind(ID3D11DeviceContext* ctx, UINT texSlot) const;

private:
    enum MapIndex { Near, Wide, MapCount };

    // Light-space box of one drawn map.
    struct View
    {
        DirectX::XMFLOAT4X4 basis = {}; // world -> light space
        DirectX::XMFLOAT3   boxMin = {}, boxMax = {};
        DirectX::XMFLOAT3   toLight = {};
        uint64_t            casterHash = 0;
        float               texelWorld = 0.0f; // larger of the two texel sides (m)
    };

    struct Map
    {
        uint32_t resolution = 0;
        uint32_t tilesPerSide = 1;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilView>   dsv[2];
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv[2];
        int      front = 0;
        bool     valid = false;
        View     active;
        bool     drawing = false; // `pending` is being drawn into the back buffer
        View     pending;
        uint32_t nextTile = 0;
    };

    struct ShadowCBData { DirectX::XMFLOAT4X4 viewProj; };
    // Mirrors FarSunShadowCB in FarSunShadow.hlsli.
    struct FarSunShadowCBData
    {
        DirectX::XMFLOAT4X4 viewProj[MapCount];
        DirectX::XMFLOAT4   params[MapCount]; // 1 / resolution, texel (m), 1 / depth range, enabled
    };
    static_assert(sizeof(FarSunShadowCBData) == 160, "FarSunShadowCBData must match FarSunShadowCB");

    bool CreateMap(Map& map, uint32_t resolution, uint32_t tilesPerSide);
    bool ResizeMaps(const AABB& levelBounds, float texelSize, uint32_t maxResolution);
    bool IsDue(MapIndex index, const View& level, DirectX::FXMVECTOR eye, float nearHalf) const;
    void StartRedraw(MapIndex index, const View& level, DirectX::FXMVECTOR eye, float nearHalf);
    bool StartDueRedraws(const View& level, DirectX::FXMVECTOR eye, float texelSize);
    uint32_t DrawDueTiles(ID3D11DeviceContext* ctx, ShadowBatcher& batcher, const ShadowCasterList& casters, Map& map);
    uint32_t DrawTile(ID3D11DeviceContext* ctx, ShadowBatcher& batcher, const ShadowCasterList& casters, Map& map);

    ID3D11Device* m_device = nullptr;
    Map  m_maps[MapCount];
    bool m_dirty = true;

    const ShaderPermutation* m_opaquePerm = nullptr;
    const ShaderPermutation* m_cutoutPerm = nullptr;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> m_opaqueRS;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> m_cutoutRS;
    ConstantBuffer<ShadowCBData>       m_shadowCB;
    ConstantBuffer<FarSunShadowCBData> m_cb;
};

} // namespace SE
