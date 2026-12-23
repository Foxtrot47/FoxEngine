#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include <vector>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/Frustum.h"
#include "Engine/Renderer/IndexBuffer.h"
#include "Engine/Renderer/ShadowMaterial.h"
#include "Engine/Renderer/VertexBuffer.h"

namespace SE {

// ShadowDepth.hlsl for one depth target and bias.
struct ShadowPipelines
{
    Rhi::PipelinePtr opaque;    // back faces culled, positions only, no pixel shader (fast Z)
    Rhi::PipelinePtr cutout;    // two-sided, alpha-tested
    Rhi::PipelinePtr billboard; // two-sided, no pixel shader

    // raster.cull is ignored. False (logged) when a shader does not compile.
    bool Create(Rhi::Device& device, Rhi::Format depthFormat, Rhi::RasterState raster, Rhi::Compare compare);
};

// What a shadow pass (CSM cascade, atlas tile) gives the batcher.
struct ShadowPassConfig
{
    const ShadowPipelines* pipelines = nullptr;
    Rhi::BufferSlice       viewProj;                // b0
    DirectX::XMFLOAT4      facing = {};             // w=0: direction toward light; w=1: light world pos
    float                  minCasterSize = 0.0f;    // world AABB max-extent threshold (0 = no small-caster cull)
    bool                   skipNearPlane = false;   // true for pancaked directional cascades
};

// Shared frustum-culling, state-sorting, and instanced draw executor for all shadow passes.
// Splits draws into an opaque depth-only pass (no pixel shader, no per-submesh constants)
// and a two-sided cutout/billboard pass, instancing identical (mesh, submesh, material) runs.
class ShadowBatcher
{
public:
    bool Init(Rhi::Device& device);

    // Culls casters against the frustum and issues instanced opaque, then cutout/billboard
    // draws. Inside a depth-only render pass with the viewport set.
    // Returns the number of draws.
    uint32_t DrawPass(Rhi::Device& device, const ShadowCasterList& casters, const Frustum& frustum,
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
        const Texture2D* albedo = nullptr;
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

    Rhi::SamplerPtr m_alphaSampler;
    SplitMeshVB                          m_sphereVB;
    IndexBuffer                          m_sphereIB;

    // Reusable per-pass scratch buffers (no steady-state allocations).
    std::vector<OpaqueItem>          m_opaqueItems;
    std::vector<CutoutItem>          m_cutoutItems;
    std::vector<OpaqueGroup>         m_opaqueGroups;
    std::vector<CutoutGroup>         m_cutoutGroups;
    std::vector<DirectX::XMFLOAT4X4> m_instances;
    std::vector<DirectX::XMFLOAT4X4> m_visibleSpheres;
};

} // namespace SE
