#pragma once
#include "Engine/RHI/Rhi.h"
#include <DirectXMath.h>
#include <cstdint>
#include <vector>
#include "Engine/Assets/AssetManager.h"
#include "Engine/Physics/AABB.h"
#include "Engine/Physics/Vehicle/Vehicle.h"
#include "Engine/Renderer/ForwardPipeline.h"
#include "Engine/Renderer/Mesh.h"
#include "Engine/Renderer/Texture2D.h"

namespace SE {

// Dynamic ring-buffered ribbon mesh for vehicle tire skidmarks.
// Rendered through ForwardPipeline's mesh decal pass (depth-biased, alpha-blended
// after opaque geometry) so marks receive full PBR lighting, shadows, reflections
// and appear in car mirrors without consuming projected DecalRenderer slots.
class TireMarkSystem
{
public:
    static constexpr uint32_t k_maxSegments = 4096;

    // Per-wheel ribbon continuity state, held by each VehicleInstance.
    struct TrailState
    {
        bool              active     = false;
        bool              hasSegment = false;
        DirectX::XMFLOAT3 lastPos    = {};
        DirectX::XMFLOAT3 lastLeft   = {};
        DirectX::XMFLOAT3 lastRight  = {};
        float             lastAlpha  = 0.0f;
        float             vCoord     = 0.0f;
    };

    bool Init(Rhi::Device& device, AssetHandle<Texture2D> texture);
    void Clear();

    // Advances one wheel's skidmark trail from its latest physics telemetry.
    void UpdateWheel(TrailState& trail, const WheelTelemetry& wt, float tireWidth);

    // Uploads any newly appended ribbon quads to the GPU vertex buffers.
    void Flush(Rhi::Device& device);

    // Submits the active skidmark ribbon mesh to the forward pipeline's mesh decal pass.
    void Submit(ForwardPipeline& pipeline) const;

    uint32_t GetSegmentCount() const { return m_count; }

private:
    void AppendQuad(const DirectX::XMFLOAT3& p0L, const DirectX::XMFLOAT3& p0R,
                    const DirectX::XMFLOAT3& p1L, const DirectX::XMFLOAT3& p1R,
                    const DirectX::XMFLOAT3& normal, const DirectX::XMFLOAT3& side,
                    const DirectX::XMFLOAT3& dir,
                    float v0, float v1, float alpha0, float alpha1);

    Mesh                                 m_mesh;
    std::vector<ForwardPipeline::SubMat> m_mats;
    AssetHandle<Texture2D>               m_texture;
    std::vector<MeshVertexPos>           m_positions;
    std::vector<MeshVertexAttrs>         m_attrs;
    uint32_t                             m_head  = 0;
    uint32_t                             m_uploaded = 0; // m_head at the last upload
    uint32_t                             m_count = 0;
    bool                                 m_dirty = false;
    bool                                 m_ready = false;
};

} // namespace SE
