#include "Engine/Renderer/ShadowBatcher.h"
#include "Engine/Renderer/Texture2D.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <tuple>

namespace SE {

using namespace DirectX;

namespace {

void BuildUnitSphere(float radius, int rings, int segs,
                     std::vector<MeshVertex>& verts, std::vector<uint32_t>& indices)
{
    const float pi = XM_PI;
    for (int r = 0; r <= rings; ++r)
    {
        float phi = -pi * 0.5f + pi * r / rings;
        for (int s = 0; s <= segs; ++s)
        {
            float theta = XM_2PI * s / segs;
            float cp = cosf(phi), sp = sinf(phi);
            float ct = cosf(theta), st = sinf(theta);
            MeshVertex v = {};
            v.x = cp * ct * radius; v.y = sp * radius; v.z = cp * st * radius;
            v.nx = cp * ct;         v.ny = sp;          v.nz = cp * st;
            v.u1 = v.u2 = v.u;
            v.v1 = v.v2 = v.v;
            verts.push_back(v);
        }
    }
    for (int r = 0; r < rings; ++r)
    {
        for (int s = 0; s < segs; ++s)
        {
            uint32_t i0 = static_cast<uint32_t>(r * (segs + 1) + s);
            uint32_t i1 = i0 + 1;
            uint32_t i2 = i0 + static_cast<uint32_t>(segs + 1);
            uint32_t i3 = i2 + 1;
            indices.push_back(i0); indices.push_back(i2); indices.push_back(i1);
            indices.push_back(i1); indices.push_back(i2); indices.push_back(i3);
        }
    }
}

} // namespace

bool ShadowBatcher::CutoutMaterialKey::operator==(const CutoutMaterialKey& o) const
{
    return alphaTest == o.alphaTest &&
           billboard == o.billboard &&
           albedo == o.albedo &&
           uvSet == o.uvSet &&
           alphaCutoff == o.alphaCutoff &&
           uvScale[0] == o.uvScale[0] && uvScale[1] == o.uvScale[1] &&
           uvOffset[0] == o.uvOffset[0] && uvOffset[1] == o.uvOffset[1];
}

bool ShadowBatcher::CutoutMaterialKey::operator<(const CutoutMaterialKey& o) const
{
    if (alphaTest != o.alphaTest) return alphaTest < o.alphaTest;
    if (billboard != o.billboard) return billboard < o.billboard;
    if (albedo != o.albedo) return std::less<const Texture2D*>()(albedo, o.albedo);
    return std::tie(uvSet, alphaCutoff, uvScale[0], uvScale[1], uvOffset[0], uvOffset[1]) <
           std::tie(o.uvSet, o.alphaCutoff, o.uvScale[0], o.uvScale[1], o.uvOffset[0], o.uvOffset[1]);
}

bool ShadowPipelines::Create(Rhi::Device& device, Rhi::Format depthFormat, Rhi::RasterState raster, Rhi::Compare compare)
{
    using Rhi::Format;
    const char* shader = "Engine/Shaders/ShadowDepth.hlsl";
    // Stream 0: positions, 1: MeshVertexAttrs, 2: world matrix per instance.
    Rhi::GraphicsPipelineDesc desc;
    desc.streams    = { { sizeof(MeshVertexPos) }, { sizeof(MeshVertexAttrs) }, { sizeof(XMFLOAT4X4), true } };
    desc.attributes = { { "POSITION", 0, Format::RGB32_Float, 0, 0 },
                        { "WORLD", 0, Format::RGBA32_Float, 0, 2 },  { "WORLD", 1, Format::RGBA32_Float, 16, 2 },
                        { "WORLD", 2, Format::RGBA32_Float, 32, 2 }, { "WORLD", 3, Format::RGBA32_Float, 48, 2 } };
    desc.raster      = raster;
    desc.depth       = { true, true, compare };
    desc.depthFormat = depthFormat;
    desc.name        = "shadow opaque";
    desc.vertex      = { shader, "VS_Main", {} };
    desc.raster.cull = Rhi::Cull::Back;
    opaque = device.CreatePipeline(desc);

    desc.name           = "shadow billboard";
    desc.vertex.defines = { { "SHADOW_ALPHA_TEST", "1" } };
    desc.raster.cull    = Rhi::Cull::None;
    desc.attributes.push_back({ "TEXCOORD", 0, Format::RG32_Float, static_cast<uint32_t>(offsetof(MeshVertexAttrs, u)), 1 });
    desc.attributes.push_back({ "TEXCOORD", 1, Format::RG32_Float, static_cast<uint32_t>(offsetof(MeshVertexAttrs, u1)), 1 });
    desc.attributes.push_back({ "TEXCOORD", 2, Format::RG32_Float, static_cast<uint32_t>(offsetof(MeshVertexAttrs, u2)), 1 });
    billboard = device.CreatePipeline(desc);

    desc.name  = "shadow cutout";
    desc.pixel = { shader, "PS_Main", desc.vertex.defines };
    cutout = device.CreatePipeline(desc);
    return opaque && cutout && billboard;
}

bool ShadowBatcher::Init(Rhi::Device& device)
{
    m_alphaSampler = device.CreateSampler({});
    if (!m_alphaSampler)
        return false;

    std::vector<MeshVertex> verts;
    std::vector<uint32_t>   idx;
    BuildUnitSphere(1.0f, 16, 16, verts, idx);
    m_sphere = CreateGeometry(device, verts.data(), verts.size(), idx.data(), idx.size());
    return m_sphere != nullptr;
}

uint32_t ShadowBatcher::DrawPass(Rhi::Device& device,
                                 const ShadowCasterList& casters,
                                 const Frustum& frustum,
                                 const ShadowPassConfig& cfg)
{
    m_opaqueItems.clear();
    m_cutoutItems.clear();
    m_opaqueGroups.clear();
    m_cutoutGroups.clear();
    m_instances.clear();
    m_visibleSpheres.clear();

    const auto testBounds = [&](const AABB& bounds) {
        if (!bounds.IsValid())
            return true;
        if (cfg.minCasterSize > 0.0f)
        {
            const float dx = bounds.max.x - bounds.min.x;
            const float dy = bounds.max.y - bounds.min.y;
            const float dz = bounds.max.z - bounds.min.z;
            if ((std::max)({ dx, dy, dz }) < cfg.minCasterSize)
                return false;
        }
        return cfg.skipNearPlane ? frustum.TestAABBNoNear(bounds) : frustum.TestAABB(bounds);
    };

    const auto inSet = [&](bool isLevel) {
        return cfg.casterSet == ShadowCasterSet::All || (cfg.casterSet == ShadowCasterSet::Level) == isLevel;
    };

    const auto& meshes = casters.Meshes();
    const auto& subMeshBounds = casters.SubMeshBounds();
    for (uint32_t ci = 0; ci < static_cast<uint32_t>(meshes.size()); ++ci)
    {
        const ShadowCaster& caster = meshes[ci];
        if (!caster.mesh || !inSet(caster.isLevel))
            continue;
        if (!testBounds(caster.worldBounds))
            continue;

        const uint32_t count = caster.mesh->GetSubMeshCount();
        const auto* subMeshes = caster.subMeshes;
        const XMMATRIX model = XMLoadFloat4x4(&caster.model);
        m_clusterVisible.clear();
        for (const AABB& bounds : caster.mesh->GetInstanceClusters())
            m_clusterVisible.push_back(testBounds(Frustum::TransformAABB(bounds, model)));
        for (uint32_t si = 0; si < count; ++si)
        {
            const bool hasSub = subMeshes && si < subMeshes->size();
            if (hasSub && !(*subMeshes)[si].cast)
                continue;
            if (count > 1)
            {
                const AABB& sb = subMeshBounds[caster.firstSubMeshBounds + si];
                if (!testBounds(sb))
                    continue;
            }

            // An instanced submesh is a group of its own: gather its placements in view now.
            const std::vector<MeshInstance>& instances = caster.mesh->GetSubMeshInstances(si);
            const uint32_t firstInstance = static_cast<uint32_t>(m_instances.size());
            for (const MeshInstanceRun& run : caster.mesh->GetSubMeshInstanceRuns(si))
            {
                if (!m_clusterVisible[run.cluster])
                    continue;
                for (uint32_t k = run.first; k < run.first + run.count; ++k)
                    if (testBounds(Frustum::TransformAABB(instances[k].bounds, model)))
                        XMStoreFloat4x4(&m_instances.emplace_back(), XMLoadFloat4x4(&instances[k].transform) * model);
            }
            const uint32_t instanceCount = static_cast<uint32_t>(m_instances.size()) - firstInstance;
            if (!instances.empty() && instanceCount == 0)
                continue;

            const bool alphaTest = hasSub && (*subMeshes)[si].alphaCutoff > 0.0f &&
                                   (*subMeshes)[si].albedo != nullptr;
            const bool billboard = hasSub && (*subMeshes)[si].billboard;
            if (!alphaTest && !billboard)
            {
                if (instances.empty())
                    m_opaqueItems.push_back({ caster.mesh, si, ci });
                else
                    m_opaqueGroups.push_back({ caster.mesh, si, firstInstance, instanceCount });
            }
            else
            {
                const ShadowSubMesh& sub = (*subMeshes)[si];
                CutoutItem item;
                item.mesh        = caster.mesh;
                item.subMesh     = si;
                item.casterIndex = ci;
                item.mat.alphaTest   = alphaTest;
                item.mat.billboard   = billboard;
                item.mat.albedo      = alphaTest ? sub.albedo : nullptr;
                item.mat.alphaCutoff = alphaTest ? sub.alphaCutoff : 0.0f;
                item.mat.uvSet       = sub.uvSet;
                item.mat.uvScale[0]  = sub.uvScale[0];
                item.mat.uvScale[1]  = sub.uvScale[1];
                item.mat.uvOffset[0] = sub.uvOffset[0];
                item.mat.uvOffset[1] = sub.uvOffset[1];
                if (instances.empty())
                    m_cutoutItems.push_back(item);
                else
                    m_cutoutGroups.push_back({ item.mat, caster.mesh, si, firstInstance, instanceCount });
            }
        }
    }

    for (const ShadowSphereCaster& sphere : casters.Spheres())
    {
        if (!inSet(sphere.isStatic))
            continue;
        if (cfg.minCasterSize > 0.0f && sphere.radius * 2.0f < cfg.minCasterSize)
            continue;
        const AABB bounds = sphere.Bounds();
        if (!(cfg.skipNearPlane ? frustum.TestAABBNoNear(bounds) : frustum.TestAABB(bounds)))
            continue;
        XMMATRIX model = XMMatrixScaling(sphere.radius, sphere.radius, sphere.radius) *
                         XMMatrixTranslation(sphere.position.x, sphere.position.y, sphere.position.z);
        XMFLOAT4X4 m;
        XMStoreFloat4x4(&m, model);
        m_visibleSpheres.push_back(m);
    }

    if (m_opaqueItems.empty() && m_cutoutItems.empty() && m_visibleSpheres.empty() && m_instances.empty())
        return 0;

    // Sort opaque items by (mesh, subMesh) to batch identical submeshes into single instanced draws.
    std::sort(m_opaqueItems.begin(), m_opaqueItems.end(),
        [](const OpaqueItem& a, const OpaqueItem& b) {
            if (a.mesh != b.mesh) return std::less<const Mesh*>()(a.mesh, b.mesh);
            return a.subMesh < b.subMesh;
        });

    for (size_t i = 0; i < m_opaqueItems.size();)
    {
        size_t j = i + 1;
        while (j < m_opaqueItems.size() &&
               m_opaqueItems[j].mesh == m_opaqueItems[i].mesh &&
               m_opaqueItems[j].subMesh == m_opaqueItems[i].subMesh)
            ++j;

        OpaqueGroup group;
        group.mesh          = m_opaqueItems[i].mesh;
        group.subMesh       = m_opaqueItems[i].subMesh;
        group.firstInstance = static_cast<uint32_t>(m_instances.size());
        group.count         = static_cast<uint32_t>(j - i);
        for (size_t k = i; k < j; ++k)
            m_instances.push_back(meshes[m_opaqueItems[k].casterIndex].model);
        m_opaqueGroups.push_back(group);
        i = j;
    }

    const uint32_t sphereFirstInstance = static_cast<uint32_t>(m_instances.size());
    const uint32_t sphereCount = static_cast<uint32_t>(m_visibleSpheres.size());
    if (sphereCount > 0)
        m_instances.insert(m_instances.end(), m_visibleSpheres.begin(), m_visibleSpheres.end());

    // Sort cutout/billboard items by material state then (mesh, subMesh) to minimize SRV/CB changes.
    std::sort(m_cutoutItems.begin(), m_cutoutItems.end(),
        [](const CutoutItem& a, const CutoutItem& b) {
            if (!(a.mat == b.mat)) return a.mat < b.mat;
            if (a.mesh != b.mesh) return std::less<const Mesh*>()(a.mesh, b.mesh);
            return a.subMesh < b.subMesh;
        });

    for (size_t i = 0; i < m_cutoutItems.size();)
    {
        size_t j = i + 1;
        while (j < m_cutoutItems.size() &&
               m_cutoutItems[j].mat == m_cutoutItems[i].mat &&
               m_cutoutItems[j].mesh == m_cutoutItems[i].mesh &&
               m_cutoutItems[j].subMesh == m_cutoutItems[i].subMesh)
            ++j;

        CutoutGroup group;
        group.mat           = m_cutoutItems[i].mat;
        group.mesh          = m_cutoutItems[i].mesh;
        group.subMesh       = m_cutoutItems[i].subMesh;
        group.firstInstance = static_cast<uint32_t>(m_instances.size());
        group.count         = static_cast<uint32_t>(j - i);
        for (size_t k = i; k < j; ++k)
            m_instances.push_back(meshes[m_cutoutItems[k].casterIndex].model);
        m_cutoutGroups.push_back(group);
        i = j;
    }
    std::stable_sort(m_cutoutGroups.begin(), m_cutoutGroups.end(),
        [](const CutoutGroup& a, const CutoutGroup& b) { return a.mat < b.mat; });

    Rhi::CommandList& commands = device.Commands();
    const Rhi::BufferSlice instances =
        device.Upload(m_instances.data(), m_instances.size() * sizeof(XMFLOAT4X4), Rhi::Usage::Vertex);
    uint32_t draws = 0;

    if (!m_opaqueGroups.empty() || sphereCount > 0)
    {
        commands.SetPipeline(cfg.pipelines->opaque);
        commands.SetPassBindings(Rhi::Bindings().Constants(0, cfg.viewProj));
        commands.SetVertexBuffer(2, instances);
        // One call per chunk; the order does not matter to a depth-only pass.
        m_opaqueDraws.clear();
        for (const OpaqueGroup& group : m_opaqueGroups)
            m_opaqueDraws.emplace_back(group.mesh->GetChunk(group.subMesh),
                                       group.mesh->GetDrawArguments(group.subMesh, group.count, group.firstInstance));
        if (sphereCount > 0)
            m_opaqueDraws.emplace_back(m_sphere->Chunk(), m_sphere->Arguments(m_sphere->IndexCount(), sphereCount, sphereFirstInstance));
        std::stable_sort(m_opaqueDraws.begin(), m_opaqueDraws.end(), [](const auto& a, const auto& b) {
            return std::less<const Rhi::GeometryChunk*>()(a.first, b.first);
        });
        m_arguments.clear();
        for (const auto& [chunk, arguments] : m_opaqueDraws)
            m_arguments.push_back(arguments);
        const Rhi::BufferSlice uploaded =
            device.Upload(m_arguments.data(), m_arguments.size() * sizeof(Rhi::DrawArguments), Rhi::Usage::Indirect);
        for (size_t first = 0; first < m_opaqueDraws.size();)
        {
            size_t end = first + 1;
            while (end < m_opaqueDraws.size() && m_opaqueDraws[end].first == m_opaqueDraws[first].first)
                ++end;
            m_opaqueDraws[first].first->Bind(commands, /*positionOnly=*/true);
            commands.DrawIndexedIndirect({ uploaded.buffer, uploaded.offset + first * sizeof(Rhi::DrawArguments),
                                           (end - first) * sizeof(Rhi::DrawArguments) });
            first = end;
        }
        draws += static_cast<uint32_t>(m_opaqueDraws.size());
    }

    const CutoutMaterialKey* bound = nullptr;
    for (const CutoutGroup& group : m_cutoutGroups)
    {
        if (!bound || bound->alphaTest != group.mat.alphaTest)
        {
            commands.SetPipeline(group.mat.alphaTest ? cfg.pipelines->cutout : cfg.pipelines->billboard);
            commands.SetPassBindings(Rhi::Bindings().Constants(0, cfg.viewProj).Sampler(0, m_alphaSampler));
            commands.SetVertexBuffer(2, instances);
            bound = nullptr;
        }
        if (!bound || !(*bound == group.mat))
        {
            ShadowMaterialCBData material = {};
            material.alphaCutoff = group.mat.alphaCutoff;
            material.billboard   = group.mat.billboard ? 1.0f : 0.0f;
            material.uvSet       = static_cast<float>(group.mat.uvSet);
            material.facing[0]   = cfg.facing.x;
            material.facing[1]   = cfg.facing.y;
            material.facing[2]   = cfg.facing.z;
            material.facing[3]   = cfg.facing.w;
            material.albedoST[0] = group.mat.uvScale[0];
            material.albedoST[1] = group.mat.uvScale[1];
            material.albedoST[2] = group.mat.uvOffset[0];
            material.albedoST[3] = group.mat.uvOffset[1];
            Rhi::Bindings bindings;
            bindings.Constants(1, device.Constants(material));
            if (group.mat.alphaTest)
                bindings.Texture(0, group.mat.albedo->View());
            commands.SetBindings(bindings);
            bound = &group.mat;
        }
        group.mesh->DrawSubMesh(commands, group.subMesh, group.count, group.firstInstance, /*positionOnly=*/false);
        ++draws;
    }
    return draws;
}

} // namespace SE
