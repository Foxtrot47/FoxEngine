#pragma once
#include <d3d11.h>
#include <DirectXMath.h>
#include <cstdint>
#include <vector>
#include "Engine/Physics/AABB.h"
#include "Engine/Renderer/Frustum.h"
#include "Engine/Renderer/Mesh.h"

namespace SE {

// Per-submesh inputs for the shadow passes.
struct ShadowSubMesh
{
    ID3D11ShaderResourceView* albedo = nullptr;
    float   alphaCutoff = 0.0f; // 0 = opaque (no alpha test)
    uint8_t uvSet = 0;          // 0..2 mesh UV sets, 3 = world X/Z planar
    float   uvScale[2]  = { 1.0f, 1.0f };
    float   uvOffset[2] = { 0.0f, 0.0f };
    bool    cast = true;        // false for transparent materials
    bool    billboard = false;  // cylindrical billboard: the card turns to face the light
};

// ShadowDepth.hlsl / PointShadowDepth.hlsl ShadowMaterialCB (b1, VS and PS).
struct ShadowMaterialCBData
{
    float alphaCutoff;
    float billboard;   // 1: expand the billboard card toward facing
    float uvSet;       // 0..2 mesh UV set, 3 = world X/Z
    float _pad;
    float facing[4];   // w = 0: xyz world direction toward the light; w = 1: xyz light world position
    float albedoST[4]; // xy scale, zw offset
};
static_assert(sizeof(ShadowMaterialCBData) == 48, "ShadowMaterialCBData must match HLSL ShadowMaterialCB");

// Pre-transformed mesh caster collected once per frame and reused across all shadow views.
struct ShadowCaster
{
    const Mesh*                       mesh = nullptr;
    DirectX::XMFLOAT4X4               model = {};
    AABB                              worldBounds;
    const std::vector<ShadowSubMesh>* subMeshes = nullptr;
    // Start offset into ShadowCasterList::SubMeshBounds() when mesh->GetSubMeshCount() > 1.
    uint32_t                          firstSubMeshBounds = 0;
};

struct ShadowSphereCaster
{
    DirectX::XMFLOAT3 position = {};
    float             radius = 1.0f;
};

// Flat list of shadow casters with precomputed world-space AABBs so multi-cascade
// and multi-face shadow passes never re-walk the scene or re-transform bounds.
class ShadowCasterList
{
public:
    void Clear()
    {
        m_meshes.clear();
        m_subMeshBounds.clear();
        m_spheres.clear();
    }

    void AddMesh(const Mesh& mesh, DirectX::FXMMATRIX model,
                 const std::vector<ShadowSubMesh>& subMeshes)
    {
        ShadowCaster caster;
        caster.mesh      = &mesh;
        caster.subMeshes = &subMeshes;
        DirectX::XMStoreFloat4x4(&caster.model, model);
        if (mesh.GetBounds().IsValid())
            caster.worldBounds = Frustum::TransformAABB(mesh.GetBounds(), model);

        const uint32_t count = mesh.GetSubMeshCount();
        if (count > 1)
        {
            caster.firstSubMeshBounds = static_cast<uint32_t>(m_subMeshBounds.size());
            m_subMeshBounds.resize(caster.firstSubMeshBounds + count);
            for (uint32_t i = 0; i < count; ++i)
            {
                if (i < subMeshes.size() && !subMeshes[i].cast)
                    continue;
                const AABB& local = mesh.GetSubMeshBounds(i);
                if (local.IsValid())
                    m_subMeshBounds[caster.firstSubMeshBounds + i] =
                        Frustum::TransformAABB(local, model);
            }
        }
        m_meshes.push_back(caster);
    }

    void AddSphere(DirectX::XMFLOAT3 position, float radius)
    {
        m_spheres.push_back({ position, radius });
    }

    const std::vector<ShadowCaster>&       Meshes() const { return m_meshes; }
    const std::vector<AABB>&               SubMeshBounds() const { return m_subMeshBounds; }
    const std::vector<ShadowSphereCaster>& Spheres() const { return m_spheres; }

private:
    std::vector<ShadowCaster>       m_meshes;
    std::vector<AABB>               m_subMeshBounds;
    std::vector<ShadowSphereCaster> m_spheres;
};

} // namespace SE
