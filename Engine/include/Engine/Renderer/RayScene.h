#pragma once
#include <DirectXMath.h>
#include <vector>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/ForwardPipeline.h"
#include "Engine/Renderer/RenderTarget.h"

namespace SE {

// The scene as rays see it, rebuilt every frame: opaque and cutout surfaces with their materials.
// Blended surfaces (glass, mesh decals, particles) are left out.
class RayScene
{
public:
    // Stays unsupported without ray tracing, or when something fails (logged).
    void Init(Rhi::Device& device);
    bool IsSupported() const { return m_scene != nullptr; }

    void Clear();
    void AddMesh(Rhi::Device& device, const ForwardPipeline& pipeline, const Mesh& mesh, DirectX::FXMMATRIX model,
                 const std::vector<ForwardPipeline::SubMat>& materials, bool castsShadows, bool receivesDecals);
    // ForwardPipeline::Sphere or Plane.
    void AddShape(Rhi::Device& device, const Rhi::Geometry& shape, DirectX::FXMMATRIX model,
                  const ForwardPipeline::MaterialData& material, uint64_t decalMask);
    // Between render passes, once everything is added.
    void Build(Rhi::Device& device);
    // Changes when anything in the scene does.
    uint64_t Hash() const;
    // What RayScene.hlsli reads: t33, t34 and the scene.
    void Bind(Rhi::Bindings& bindings) const;

    // Traces the camera's rays and paints what they hit over `target`; red where the depth buffer
    // has something nearer, yellow where it has something farther.
    void DrawComparison(Rhi::Device& device, RenderTarget& target, DirectX::FXMMATRIX view, DirectX::CXMMATRIX proj);

private:
    // RayScene.hlsli RayPart: one submesh of one instance.
    struct Part
    {
        uint64_t positions, attributes, indices;
        uint32_t triangles;
        uint32_t material; // into m_materials
        uint32_t decalMask[2];
    };
    struct Shape
    {
        const Rhi::Geometry*          geometry;
        Rhi::AccelerationStructurePtr structure;
    };
    void AddInstance(const Rhi::AccelerationStructure& mesh, DirectX::FXMMATRIX model, uint32_t firstPart, bool castsShadows);

    Rhi::AccelerationStructurePtr                 m_scene;
    Rhi::PipelinePtr                              m_comparison;
    std::vector<Shape>                            m_shapes;
    std::vector<Rhi::RayInstance>                 m_instances;
    std::vector<Part>                             m_parts;
    std::vector<ForwardPipeline::MaterialData>    m_materials;
    std::vector<RayVisibility>                    m_visibility; // scratch
    Rhi::BufferSlice                              m_partTable, m_materialTable; // this frame's
    Rhi::SamplerPtr                               m_sampler;
};

} // namespace SE
