#include "Engine/Renderer/RayScene.h"
#include "Engine/Core/CacheFile.h"
#include "Engine/Renderer/Fullscreen.h"
#include <algorithm>

namespace SE {

using namespace DirectX;

void RayScene::Init(Rhi::Device& device)
{
    if (!device.RayTracing())
        return;
    m_comparison = CreateFullscreenPipeline(device, "Engine/Shaders/RaySceneView.hlsl", {}, Rhi::Format::RGBA16_Float);
    m_sampler = device.CreateSampler({});
    if (m_comparison && m_sampler)
        m_scene = device.CreateRayScene("ray scene");
}

void RayScene::Clear()
{
    m_instances.clear();
    m_parts.clear();
    m_materials.clear();
}

void RayScene::AddInstance(const Rhi::AccelerationStructure& mesh, FXMMATRIX model, uint32_t firstPart, bool castsShadows)
{
    Rhi::RayInstance& instance = m_instances.emplace_back();
    instance.mesh = &mesh;
    instance.id   = firstPart;
    instance.mask = castsShadows ? 3 : 1; // RayScene.hlsli RAY_VISIBLE, RAY_SHADOW
    XMStoreFloat3x4(reinterpret_cast<XMFLOAT3X4*>(instance.transform), model);
}

void RayScene::AddMesh(Rhi::Device& device, const ForwardPipeline& pipeline, const Mesh& mesh, FXMMATRIX model,
                       const std::vector<ForwardPipeline::SubMat>& materials, bool castsShadows, bool receivesDecals)
{
    m_visibility.clear();
    for (const ForwardPipeline::SubMat& mat : materials)
        m_visibility.push_back(mat.decal || mat.alphaMode == AlphaMode::Transparent ? RayVisibility::None
                               : mat.alphaMode == AlphaMode::Cutout                ? RayVisibility::Cutout
                                                                                    : RayVisibility::Opaque);
    for (const RayMesh::Group& group : mesh.GetRayMesh(device, m_visibility).groups)
    {
        // Every part of a group has the same placements.
        const std::vector<MeshInstance>& placements = mesh.GetSubMeshInstances(group.parts[0].subMesh);
        const uint32_t firstPart = static_cast<uint32_t>(m_parts.size());
        if (placements.empty())
            AddInstance(*group.structure, model, firstPart, castsShadows);
        for (const MeshInstance& placement : placements)
            AddInstance(*group.structure, XMLoadFloat4x4(&placement.transform) * model, firstPart, castsShadows);
        for (const RayMesh::Part& part : group.parts)
        {
            const AABB& bounds = mesh.GetSubMeshBounds(part.subMesh);
            const uint64_t decals = !receivesDecals ? 0 : pipeline.DecalMaskFor(
                Frustum::TransformAABB(bounds.IsValid() ? bounds : mesh.GetBounds(), model));
            m_parts.push_back({ part.positions, part.attributes, part.indices, part.triangles, static_cast<uint32_t>(m_materials.size()),
                                { static_cast<uint32_t>(decals), static_cast<uint32_t>(decals >> 32) } });
            m_materials.push_back(pipeline.BuildMaterial(materials[part.subMesh]));
        }
    }
}

void RayScene::AddShape(Rhi::Device& device, const Rhi::Geometry& shape, FXMMATRIX model,
                        const ForwardPipeline::MaterialData& material, uint64_t decalMask)
{
    const Rhi::RayTriangles triangles = shape.Triangles(/*opaque=*/true);
    auto known = std::find_if(m_shapes.begin(), m_shapes.end(), [&](const Shape& s) { return s.geometry == &shape; });
    if (known == m_shapes.end())
        known = m_shapes.insert(known, { &shape, device.CreateRayMesh({ triangles }, "ray shape") });
    if (!known->structure)
        return;
    AddInstance(*known->structure, model, static_cast<uint32_t>(m_parts.size()), /*castsShadows=*/true);
    m_parts.push_back({ device.Address(triangles.positions), device.Address(shape.Attributes()), device.Address(triangles.indices),
                        shape.IndexCount() / 3, static_cast<uint32_t>(m_materials.size()),
                        { static_cast<uint32_t>(decalMask), static_cast<uint32_t>(decalMask >> 32) } });
    m_materials.push_back(material);
}

void RayScene::Build(Rhi::Device& device)
{
    device.Commands().BuildRayScene(*m_scene, m_instances.data(), static_cast<uint32_t>(m_instances.size()));
    m_partTable = m_materialTable = {};
    if (m_parts.empty())
        return;
    m_partTable = device.Upload(m_parts.data(), m_parts.size() * sizeof(m_parts[0]), Rhi::Usage::ShaderRead);
    m_materialTable = device.Upload(m_materials.data(), m_materials.size() * sizeof(m_materials[0]), Rhi::Usage::ShaderRead);
}

uint64_t RayScene::Hash() const
{
    uint64_t hash = HashBytes(m_materials.data(), m_materials.size() * sizeof(m_materials[0])) * 31 +
                    HashBytes(m_parts.data(), m_parts.size() * sizeof(m_parts[0]));
    for (const Rhi::RayInstance& instance : m_instances)
        hash = hash * 31 + HashBytes(instance.transform, sizeof(instance.transform)) + instance.mask;
    return hash;
}

void RayScene::Bind(Rhi::Bindings& bindings) const
{
    bindings.Buffer(33, m_materialTable).Buffer(34, m_partTable).Sampler(0, m_sampler).RayScene(m_scene);
}

void RayScene::DrawComparison(Rhi::Device& device, RenderTarget& target, FXMMATRIX view, CXMMATRIX proj)
{
    struct
    {
        XMFLOAT4X4 invView, invProj;
        float      depthScale, depthOffset; // depth = (z * scale + offset) / w
        float      orthographic;
        float      height;
    } constants = {};
    XMStoreFloat4x4(&constants.invView, XMMatrixInverse(nullptr, view));
    XMStoreFloat4x4(&constants.invProj, XMMatrixInverse(nullptr, proj));
    XMFLOAT4X4 p;
    XMStoreFloat4x4(&p, proj);
    constants.depthScale   = p._33;
    constants.depthOffset  = p._43;
    constants.orthographic = p._34 == 0.0f ? 1.0f : 0.0f;
    constants.height       = static_cast<float>(target.GetHeight());
    Rhi::CommandList& commands = device.Commands();
    target.DepthTo(commands, Rhi::State::ShaderRead);
    Rhi::Bindings bindings;
    bindings.Constants(0, device.Constants(constants)).Texture(0, target.GetDepthTexture());
    Bind(bindings);
    DrawFullscreen(commands, m_comparison, target, bindings);
}

} // namespace SE
