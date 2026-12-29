#pragma once
#include <d3d11.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <cstdint>
#include <vector>
#include "Engine/Renderer/ConstantBuffer.h"
#include "Engine/Renderer/Frustum.h"
#include "Engine/Renderer/IndexBuffer.h"
#include "Engine/Renderer/ShaderLibrary.h"
#include "Engine/Renderer/ShadowMaterial.h"
#include "Engine/Renderer/VertexBuffer.h"

namespace SE {

// Which casters a pass draws: the level's own meshes and static spheres, the others, or both.
enum class ShadowCasterSet : uint8_t { All, Level, Moving };

// Per-pass pipeline state supplied by a shadow pass (CSM cascade, spot light, point face).
struct ShadowPassConfig
{
    ID3D11VertexShader*    opaqueVS = nullptr;
    ID3D11PixelShader*     opaquePS = nullptr; // nullptr for depth-only passes (enables 2x fast-Z)
    ID3D11VertexShader*    cutoutVS = nullptr;
    ID3D11PixelShader*     cutoutPS = nullptr;
    ID3D11RasterizerState* opaqueRS = nullptr; // CULL_BACK (+ depth bias if depth target)
    ID3D11RasterizerState* cutoutRS = nullptr; // CULL_NONE (+ same depth bias)
    DirectX::XMFLOAT4      facing   = {};      // w=0: direction toward light; w=1: light world pos
    float                  minCasterSize = 0.0f; // world AABB max-extent threshold (0 = no small-caster cull)
    bool                   skipNearPlane = false; // true for pancaked directional cascades
    ShadowCasterSet        casterSet = ShadowCasterSet::All;
};

// Shared frustum-culling, state-sorting, and per-instance-VB draw executor for all shadow passes.
// Splits draws into an opaque depth-only pass (PS=nullptr on CSM/Spot, zero per-submesh CB churn)
// and a two-sided cutout/billboard pass, instancing identical (mesh, submesh, material) runs.
class ShadowBatcher
{
public:
    bool Init(ID3D11Device* device, ShaderLibrary& shaders);
    void Shutdown();

    // Resets the dynamic instance VB ring cursor once per frame so multiple shadow
    // passes sub-allocate with MAP_WRITE_NO_OVERWRITE instead of discarding every pass.
    void BeginFrame() { m_instanceCursor = 0; }

    // Culls casters against frustum, uploads visible instance transforms to vertex slot 1,
    // and issues instanced opaque then cutout/billboard draws.
    // Caller must already bind RTV/DSV, viewport, and b0 (ViewProj / LightPos).
    // Returns the number of DrawIndexedInstanced calls issued.
    uint32_t DrawPass(ID3D11DeviceContext* ctx,
                      const ShadowCasterList& casters,
                      const Frustum& frustum,
                      const ShadowPassConfig& cfg);

private:
    struct OpaqueItem
    {
        const Mesh* mesh = nullptr;
        uint32_t    subMesh = 0;
        uint32_t    casterIndex = 0;
    };

    struct CutoutMaterialKey
    {
        ID3D11ShaderResourceView* albedo = nullptr;
        float   alphaCutoff = 0.0f;
        float   uvScale[2]  = { 1.0f, 1.0f };
        float   uvOffset[2] = { 0.0f, 0.0f };
        uint8_t uvSet       = 0;
        bool    alphaTest   = false;
        bool    billboard   = false;

        bool operator==(const CutoutMaterialKey& o) const;
        bool operator<(const CutoutMaterialKey& o) const;
    };

    struct CutoutItem
    {
        CutoutMaterialKey mat;
        const Mesh*       mesh = nullptr;
        uint32_t          subMesh = 0;
        uint32_t          casterIndex = 0;
    };

    struct OpaqueGroup
    {
        const Mesh* mesh = nullptr;
        uint32_t    subMesh = 0;
        uint32_t    firstInstance = 0;
        uint32_t    count = 0;
    };

    struct CutoutGroup
    {
        CutoutMaterialKey mat;
        const Mesh*       mesh = nullptr;
        uint32_t          subMesh = 0;
        uint32_t          firstInstance = 0;
        uint32_t          count = 0;
    };

    bool UploadInstances(ID3D11DeviceContext* ctx, uint32_t& outBaseInstance);

    Microsoft::WRL::ComPtr<ID3D11InputLayout>  m_opaqueLayout;
    Microsoft::WRL::ComPtr<ID3D11InputLayout>  m_cutoutLayout;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_alphaSampler;
    Microsoft::WRL::ComPtr<ID3D11Buffer>       m_instanceVB;
    uint32_t                                   m_instanceCapacity = 0;
    uint32_t                                   m_instanceCursor   = 0;

    ConstantBuffer<ShadowMaterialCBData> m_materialCB;
    SplitMeshVB                          m_sphereVB;
    IndexBuffer                          m_sphereIB;

    // Reusable per-pass scratch buffers (no steady-state allocations).
    std::vector<OpaqueItem>          m_opaqueItems;
    std::vector<CutoutItem>          m_cutoutItems;
    std::vector<OpaqueGroup>         m_opaqueGroups;
    std::vector<CutoutGroup>         m_cutoutGroups;
    std::vector<DirectX::XMFLOAT4X4> m_instances;
    std::vector<DirectX::XMFLOAT4X4> m_visibleSpheres;
    std::vector<uint8_t>             m_clusterVisible; // per instance cluster of the current mesh
};

} // namespace SE
