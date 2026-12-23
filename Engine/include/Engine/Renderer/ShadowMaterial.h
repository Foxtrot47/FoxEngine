#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include <vector>
#include "Engine/Physics/AABB.h"
#include "Engine/Renderer/Frustum.h"
#include "Engine/Renderer/Mesh.h"

namespace SE {

class Texture2D;

// Per-submesh inputs for the shadow passes.
struct ShadowSubMesh
{
    const Texture2D* albedo = nullptr; // kept alive by the material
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
    bool                              isStatic = true;
};

struct ShadowSphereCaster
{
    DirectX::XMFLOAT3 position = {};
    float             radius = 1.0f;
    bool              isStatic = false;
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
        m_staticHash = 14695981039346656037ull;
    }

    void AddMesh(const Mesh& mesh, DirectX::FXMMATRIX model,
                 const std::vector<ShadowSubMesh>& subMeshes, bool isStatic = true)
    {
        ShadowCaster caster;
        caster.mesh      = &mesh;
        caster.subMeshes = &subMeshes;
        caster.isStatic  = isStatic;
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
        if (isStatic)
        {
            const uintptr_t ptr = reinterpret_cast<uintptr_t>(&mesh);
            HashBytes(&ptr, sizeof(ptr));
            HashBytes(&caster.model, sizeof(caster.model));
        }
        m_meshes.push_back(caster);
    }

    void AddSphere(DirectX::XMFLOAT3 position, float radius, bool isStatic = false)
    {
        if (isStatic)
        {
            HashBytes(&position, sizeof(position));
            HashBytes(&radius, sizeof(radius));
        }
        m_spheres.push_back({ position, radius, isStatic });
    }

    // True if any dynamic (non-static) caster overlaps the given frustum.
    bool HasDynamicInFrustum(const Frustum& frustum) const
    {
        for (const ShadowCaster& c : m_meshes)
        {
            if (c.isStatic || !c.mesh)
                continue;
            if (!c.worldBounds.IsValid() || frustum.TestAABB(c.worldBounds))
                return true;
        }
        for (const ShadowSphereCaster& s : m_spheres)
        {
            if (s.isStatic)
                continue;
            AABB b;
            b.min = { s.position.x - s.radius, s.position.y - s.radius, s.position.z - s.radius };
            b.max = { s.position.x + s.radius, s.position.y + s.radius, s.position.z + s.radius };
            if (frustum.TestAABB(b))
                return true;
        }
        return false;
    }

    uint64_t StaticHash() const { return m_staticHash; }

    const std::vector<ShadowCaster>&       Meshes() const { return m_meshes; }
    const std::vector<AABB>&               SubMeshBounds() const { return m_subMeshBounds; }
    const std::vector<ShadowSphereCaster>& Spheres() const { return m_spheres; }

private:
    void HashBytes(const void* data, size_t size)
    {
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i)
        {
            m_staticHash ^= static_cast<uint64_t>(p[i]);
            m_staticHash *= 1099511628211ull;
        }
    }

    std::vector<ShadowCaster>       m_meshes;
    std::vector<AABB>               m_subMeshBounds;
    std::vector<ShadowSphereCaster> m_spheres;
    uint64_t                        m_staticHash = 14695981039346656037ull;
};

} // namespace SE
