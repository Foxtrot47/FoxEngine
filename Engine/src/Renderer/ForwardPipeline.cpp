#include "Engine/Renderer/ForwardPipeline.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/DecalRenderer.h"
#include "Engine/Renderer/PrimitiveMesh.h"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iterator>

namespace SE {

namespace {

void BuildWireAABB(std::vector<MeshVertex>& verts, std::vector<uint32_t>& indices)
{
    // Unit cube corners (-1..1); scaled in draw call to match AABB half-extents.
    static const float c[8][3] = {
        {-1,-1,-1}, {1,-1,-1}, {1,1,-1}, {-1,1,-1},
        {-1,-1, 1}, {1,-1, 1}, {1,1, 1}, {-1,1, 1},
    };
    for (auto& v : c) { MeshVertex mv = {}; mv.x = v[0]; mv.y = v[1]; mv.z = v[2]; verts.push_back(mv); }

    static const uint32_t edges[24] = {
        0,1, 1,2, 2,3, 3,0,   // front face
        4,5, 5,6, 6,7, 7,4,   // back face
        0,4, 1,5, 2,6, 3,7,   // connecting edges
    };
    for (auto i : edges) indices.push_back(i);
}

// Horizontal plane in XZ, Y=0, normal=(0,1,0). One quad tiled by uvScale.
void BuildPlaneMesh(float uvScale, std::vector<MeshVertex>& verts, std::vector<uint32_t>& indices)
{
    // 4 corners of a unit quad in XZ plane
    // Tangent = +X, Bitangent = +Z (standard horizontal plane TBN)
    MeshVertex v[4] = {};
    float uvs[4][2] = { {0,0}, {uvScale,0}, {uvScale,uvScale}, {0,uvScale} };
    float xs[4] = { -1,  1,  1, -1 };
    float zs[4] = { -1, -1,  1,  1 };
    for (int i = 0; i < 4; ++i)
    {
        v[i].x = xs[i]; v[i].y = 0.0f; v[i].z = zs[i];
        v[i].nx = 0.0f; v[i].ny = 1.0f; v[i].nz = 0.0f;
        v[i].u  = uvs[i][0]; v[i].v = uvs[i][1];
        v[i].u1 = v[i].u2 = v[i].u;
        v[i].v1 = v[i].v2 = v[i].v;
        v[i].tx = 1.0f; v[i].ty = 0.0f; v[i].tz = 0.0f;  // tangent = +X
        v[i].bx = 0.0f; v[i].by = 0.0f; v[i].bz = 1.0f;  // bitangent = +Z
        verts.push_back(v[i]);
    }
    // Two triangles (CCW from above)
    indices.push_back(0); indices.push_back(2); indices.push_back(1);
    indices.push_back(0); indices.push_back(3); indices.push_back(2);
}

void BuildWireSphere(int segs, std::vector<MeshVertex>& verts, std::vector<uint32_t>& indices)
{
    // Three great circles (XZ, XY, YZ planes); radius=1, scaled in draw call.
    for (int ring = 0; ring < 3; ++ring)
    {
        auto base = static_cast<uint32_t>(verts.size());
        for (int i = 0; i < segs; ++i)
        {
            float t = DirectX::XM_2PI * i / segs;
            float c = cosf(t), s = sinf(t);
            MeshVertex v = {};
            if      (ring == 0) { v.x = c; v.y = 0; v.z = s; }
            else if (ring == 1) { v.x = c; v.y = s; v.z = 0; }
            else                { v.x = 0; v.y = c; v.z = s; }
            verts.push_back(v);
        }
        for (int i = 0; i < segs; ++i)
        {
            indices.push_back(base + i);
            indices.push_back(base + (i + 1) % static_cast<uint32_t>(segs));
        }
    }
}

// MaterialData::textures order (Basic.hlsl TEX_*): whether the shader reads the texture as sRGB.
constexpr bool k_materialTextures[] = {
    true, false, false, false, true, false, // albedo, roughness, normal, metallic, emissive, occlusion
    true, false,                            // detail albedo, normal
    true, true, true, true,                 // terrain layer albedo A-D
    false, true,                            // terrain splat, overlay
    false, false, false, false,             // terrain layer normal A-D
    false, false,                           // clearcoat, coat roughness
};

uint32_t TextureIndex(Rhi::Device& device, const Texture2D* texture, uint32_t slot)
{
    return texture ? device.TextureIndex(k_materialTextures[slot] ? texture->SrgbView() : texture->View()) : 0;
}

} // anonymous namespace

void ForwardPipeline::SetTargets(Rhi::GraphicsPipelineDesc& desc, bool motion)
{
    desc.colorFormats[0] = Rhi::Format::RGBA16_Float;
    desc.colorFormats[1] = motion ? Rhi::Format::RGBA16_Float : Rhi::Format::Unknown;
    desc.colorFormats[2] = motion ? Rhi::Format::RG16_Float : Rhi::Format::Unknown;
    desc.depthFormat     = Rhi::Format::D32_Float;
}

bool ForwardPipeline::Init(Rhi::Device& device, AssetManager& assets)
{
    using Rhi::Format;
    using Rhi::Compare;
    m_device = &device;
    Rhi::GraphicsPipelineDesc base;
    base.streams = { { sizeof(MeshVertexPos) }, { sizeof(MeshVertexAttrs) } };
    const auto attribute = [](const char* semantic, uint32_t index, Format format, size_t offset) {
        return Rhi::VertexAttribute{ semantic, index, format, static_cast<uint32_t>(offset), 1 };
    };
    base.attributes = { { "POSITION", 0, Format::RGB32_Float, 0, 0 },
                        attribute("NORMAL", 0, Format::RGB32_Float, offsetof(MeshVertexAttrs, nx)),
                        attribute("TEXCOORD", 0, Format::RG32_Float, offsetof(MeshVertexAttrs, u)),
                        attribute("TANGENT", 0, Format::RGB32_Float, offsetof(MeshVertexAttrs, tx)),
                        attribute("BINORMAL", 0, Format::RGB32_Float, offsetof(MeshVertexAttrs, bx)),
                        attribute("TEXCOORD", 1, Format::RG32_Float, offsetof(MeshVertexAttrs, u1)),
                        attribute("TEXCOORD", 2, Format::RG32_Float, offsetof(MeshVertexAttrs, u2)),
                        attribute("COLOR", 0, Format::RGBA8_UNorm, offsetof(MeshVertexAttrs, color)) };
    bool ok = true;
    const auto create = [&](Rhi::GraphicsPipelineDesc desc, bool motion, const char* name) {
        SetTargets(desc, motion);
        desc.name = name;
        Rhi::PipelinePtr pipeline = device.CreatePipeline(desc);
        ok = ok && pipeline;
        return pipeline;
    };
    for (int kind = 0; kind < 2; ++kind)
    {
        Rhi::GraphicsPipelineDesc desc = base;
        desc.vertex = { "Engine/Shaders/Basic.hlsl", "VS_Main", {} };
        if (kind == static_cast<int>(MaterialKind::Terrain))
            desc.vertex.defines = { { "FOX_TERRAIN", "1" } };
        desc.pixel = desc.vertex;
        desc.pixel.entry = "PS_Main";
        for (int state = 0; state < 4; ++state)
        {
            const DrawState drawState = static_cast<DrawState>(state);
            desc.raster      = {};
            desc.raster.cull = drawState == DrawState::Opaque ? Rhi::Cull::Back : Rhi::Cull::None;
            desc.depth       = { true, true, Compare::Less };
            for (Rhi::BlendState& blend : desc.blend)
                blend = {};
            if (drawState == DrawState::Transparent || drawState == DrawState::Decal)
            {
                // Blends only the scene colour: normal and velocity stay those of the opaque
                // scene behind, and depth is not written, so GTAO, fog, TAA/FSR and motion blur
                // see through glass.
                desc.blend[0].enable    = true;
                desc.blend[0].srcColor  = Rhi::BlendFactor::SrcAlpha;
                desc.blend[0].dstColor  = Rhi::BlendFactor::InvSrcAlpha;
                desc.blend[1].writeMask = desc.blend[2].writeMask = 0;
                desc.depth.write        = false;
            }
            if (drawState == DrawState::Decal)
            {
                // Mesh decals lie a centimetre or so above the surface they mark: equal depth
                // passes, and the bias pulls them in front of it where depth precision is coarser
                // than that gap (far away, grazing angles). Kept small: the bias also lets them
                // through geometry just above the surface (tyres). In D32_FLOAT it counts units
                // of 2^-24 for depths in [0.5, 1).
                desc.depth.compare               = Compare::LessEqual;
                desc.raster.depthBias            = -4;
                desc.raster.slopeScaledDepthBias = -1.5f;
            }
            for (int motion = 0; motion < 2; ++motion)
                m_pipelines[motion][kind][state][0] = create(desc, motion != 0, "forward");
            const auto createStage = [&](const char* define, const char* name) {
                Rhi::GraphicsPipelineDesc stage = desc;
                stage.vertex.defines.push_back({ define, "1" });
                stage.pixel.defines = stage.vertex.defines;
                const bool solid = drawState == DrawState::Opaque || drawState == DrawState::Cutout;
                if (std::strcmp(define, "FOX_PREPASS") == 0)
                {
                    stage.blend[0].writeMask = 0;
                    stage.depth.compare = Compare::LessEqual; // of coincident surfaces the last wins, as with EQUAL
                }
                else if (solid)
                {
                    stage.depth = { true, false, Compare::Equal };
                    stage.blend[1].writeMask = stage.blend[2].writeMask = 0;
                }
                return create(stage, /*motion=*/true, name);
            };
            if (drawState == DrawState::Opaque || drawState == DrawState::Cutout)
                m_prepassPipelines[kind][state] = createStage("FOX_PREPASS", "prepass");
            // Glass keeps the ordinary shader: the occlusion belongs to what is behind it.
            m_litPipelines[kind][state] = drawState == DrawState::Transparent ? m_pipelines[1][kind][state][0]
                                                                              : createStage("FOX_PREPASSED", "lit");
            desc.raster           = {};
            desc.raster.cull      = Rhi::Cull::None;
            desc.raster.wireframe = true;
            for (int motion = 0; motion < 2; ++motion)
                m_pipelines[motion][kind][state][1] = create(desc, motion != 0, "forward wireframe");
        }
    }

    base.vertex      = { "Engine/Shaders/Basic.hlsl", "VS_Main", {} };
    base.pixel       = { "Engine/Shaders/Basic.hlsl", "PS_Main", {} };
    base.raster.cull = Rhi::Cull::None;
    base.depth       = { true, true, Compare::Less };
    for (int motion = 0; motion < 2; ++motion)
    {
        Rhi::GraphicsPipelineDesc lines = base;
        lines.topology = Rhi::Topology::LineList;
        m_linePipelines[motion] = create(lines, motion != 0, "debug lines");
        // Edges pulled toward the camera so they win the depth test against the shaded
        // surface they lie on.
        Rhi::GraphicsPipelineDesc overlay = base;
        overlay.raster.wireframe            = true;
        overlay.raster.depthBias            = -8;
        overlay.raster.slopeScaledDepthBias = -1.5f;
        m_wireOverlayPipelines[motion] = create(overlay, motion != 0, "wire overlay");
    }

    m_sampler      = device.CreateSampler({ Rhi::Filter::Anisotropic, Rhi::Filter::Linear, Rhi::AddressMode::Wrap, Rhi::AddressMode::Wrap, 8 });
    m_decalSampler = device.CreateSampler({ Rhi::Filter::Anisotropic, Rhi::Filter::Linear, Rhi::AddressMode::Clamp, Rhi::AddressMode::Clamp, 8 });
    m_envSampler   = device.CreateSampler({ Rhi::Filter::Linear, Rhi::Filter::Linear, Rhi::AddressMode::Wrap, Rhi::AddressMode::Clamp });
    m_clampSampler = device.CreateSampler({ Rhi::Filter::Linear, Rhi::Filter::Linear, Rhi::AddressMode::Clamp, Rhi::AddressMode::Clamp });
    if (!ok || !m_sampler || !m_decalSampler || !m_envSampler || !m_clampSampler)
        return false;

    {
        std::vector<MeshVertex> verts;
        std::vector<uint32_t>   idx;
        BuildSphereGeometry(1.0f, 16, 16, verts, idx);
        m_sphere = CreateGeometry(device, verts.data(), verts.size(), idx.data(), idx.size());
    }
    {
        std::vector<MeshVertex> verts;
        std::vector<uint32_t>   idx;
        BuildWireSphere(32, verts, idx);
        m_wireSphere = CreateGeometry(device, verts.data(), verts.size(), idx.data(), idx.size());
    }
    {
        std::vector<MeshVertex> verts;
        std::vector<uint32_t>   idx;
        BuildWireAABB(verts, idx);
        m_wireBox = CreateGeometry(device, verts.data(), verts.size(), idx.data(), idx.size());
    }
    {
        std::vector<MeshVertex> verts;
        std::vector<uint32_t>   idx;
        BuildPlaneMesh(4.0f, verts, idx);  // UV tiled 4x over the unit quad
        m_plane = CreateGeometry(device, verts.data(), verts.size(), idx.data(), idx.size());
    }

    if (!m_sphere || !m_wireSphere || !m_wireBox || !m_plane)
        return false;

    m_defaultWhite  = assets.GetDefaultWhite();
    m_defaultBlack  = assets.GetDefaultBlack();
    m_defaultNormal = assets.GetDefaultNormal();

    return true;
}

Rhi::Bindings ForwardPipeline::PassBindings(Rhi::Device& device, const Rhi::Bindings& lighting, const float* clipPlaneY) const
{
    ForwardShadowCBData frame = {
        static_cast<float>(m_cutoutFrameIndex), m_cutoutDitherWidth, m_preExposure, m_envDecode,
        ToneMap::SelfLitRefExposure(), m_rayReflectionLimit, m_rayReflectionExposure, m_time };
    PlanarReflectionCBData planar = {};
    DirectX::XMStoreFloat4x4(&planar.reflectionViewProj, DirectX::XMMatrixIdentity());
    if (clipPlaneY)
    {
        planar.planeY      = *clipPlaneY;
        planar.clipEnabled = 1.0f;
    }
    Rhi::Bindings pass = lighting;
    pass.Constants(4, device.Constants(frame)).Constants(7, device.Constants(planar));
    pass.Sampler(0, m_sampler).Sampler(3, m_decalSampler).Sampler(4, m_envSampler).Sampler(5, m_clampSampler);
    if (m_decals)
        m_decals->Bind(pass);
    return pass;
}

void ForwardPipeline::Begin(Rhi::Device& device, DirectX::XMMATRIX view, DirectX::XMMATRIX proj,
                            const Rhi::Bindings& lighting, bool motion, const float* clipPlaneY, Stage stage)
{
    m_device   = &device;
    m_motion   = motion;
    m_stage    = stage;
    m_twoSided = clipPlaneY != nullptr;
    m_view = view;
    m_proj = proj;
    // Zero-velocity defaults; SetTemporalMatrices() overrides for TAA frames.
    m_viewProjNoJitter = DirectX::XMMatrixMultiply(view, proj);
    m_prevViewProj     = m_viewProjNoJitter;
    m_frustum.ExtractFromVP(DirectX::XMMatrixMultiply(view, proj));
    m_queue.Clear();
    m_queuedDraws.clear();
    m_instanceData.clear();
    m_occlusion = nullptr;
    if (stage != Stage::Lit) // which draws and counts what the prepass collected
    {
        m_draws.clear();
        m_lastDrawCalls = m_lastCulled = m_lastOccluded = m_lastInstancedDraws = m_lastInstancedItems = 0;
    }

    Rhi::Bindings pass = PassBindings(device, lighting, clipPlaneY);
    if (stage == Stage::Lit)
        pass.Texture(13, m_ambientVisibility ? Rhi::TextureView(m_ambientVisibility) : m_defaultWhite->View())
            .Texture(14, m_contactShadow ? Rhi::TextureView(m_contactShadow) : m_defaultWhite->View());
    if (stage == Stage::Lit && m_rayReflections)
        pass.Texture(15, m_rayReflections).Texture(16, m_rayReflectionZ);
    m_boundPipeline.reset();
    SetPipeline(DrawState::Opaque, MaterialKind::Standard);
    device.Commands().SetPassBindings(pass);
}

void ForwardPipeline::SetPipeline(const Rhi::PipelinePtr& pipeline)
{
    if (pipeline == m_boundPipeline)
        return;
    m_device->Commands().SetPipeline(pipeline);
    m_boundPipeline = pipeline;
}

void ForwardPipeline::SetPipeline(DrawState state, MaterialKind kind)
{
    if (m_twoSided && state == DrawState::Opaque)
        state = DrawState::Cutout; // the same but two-sided
    if (m_stage != Stage::Full)
        return SetPipeline(m_stage == Stage::Prepass ? m_prepassPipelines[static_cast<int>(kind)][static_cast<int>(state)]
                                                     : m_litPipelines[static_cast<int>(kind)][static_cast<int>(state)]);
    SetPipeline(m_pipelines[m_motion ? 1 : 0][static_cast<int>(kind)][static_cast<int>(state)]
                           [viewShading == ViewShading::Wireframe ? 1 : 0]);
}

void ForwardPipeline::SetCutoutDither(uint32_t frameIndex, float width)
{
    m_cutoutFrameIndex  = frameIndex;
    m_cutoutDitherWidth = width;
}

void ForwardPipeline::SetRadianceScales(float preExposure, float envDecode)
{
    m_preExposure = preExposure;
    m_envDecode   = envDecode;
}

void ForwardPipeline::SetTemporalMatrices(DirectX::XMMATRIX prevViewProj,
                                          DirectX::XMMATRIX viewProjNoJitter)
{
    m_prevViewProj     = prevViewProj;
    m_viewProjNoJitter = viewProjNoJitter;
}

ForwardPipeline::InstanceData ForwardPipeline::MakeInstance(DirectX::FXMMATRIX model, DirectX::CXMMATRIX prevModel,
                                                            uint64_t decalMask, uint32_t material)
{
    InstanceData data = {};
    DirectX::XMStoreFloat4x4(&data.model, model);
    DirectX::XMStoreFloat4x4(&data.prevModel, prevModel);
    data.decalMask[0]  = static_cast<uint32_t>(decalMask);
    data.decalMask[1]  = static_cast<uint32_t>(decalMask >> 32);
    data.materialIndex = material;
    return data;
}

Rhi::Bindings ForwardPipeline::DrawBindings(const InstanceData* instances, size_t instanceCount,
                                            const MaterialData* materials, size_t materialCount)
{
    ViewCBData cb = {};
    DirectX::XMStoreFloat4x4(&cb.view,             m_view);
    DirectX::XMStoreFloat4x4(&cb.projection,       m_proj);
    DirectX::XMStoreFloat4x4(&cb.viewProjNoJitter, m_viewProjNoJitter);
    DirectX::XMStoreFloat4x4(&cb.prevViewProj,     m_prevViewProj);
    Rhi::Bindings bindings;
    bindings.Constants(0, m_device->Constants(cb))
        .Buffer(29, m_device->Upload(instances, instanceCount * sizeof(InstanceData), Rhi::Usage::ShaderRead))
        .Buffer(33, m_device->Upload(materials, materialCount * sizeof(MaterialData), Rhi::Usage::ShaderRead));
    return bindings;
}

uint64_t ForwardPipeline::DecalMaskFor(const AABB& worldBounds) const
{
    if (!m_decals || !worldBounds.IsValid())
        return 0;
    const uint32_t count = m_decals->GetCount();
    const AABB* bounds = m_decals->GetBounds();
    uint64_t mask = 0;
    for (uint32_t i = 0; i < count; ++i)
        if (bounds[i].Overlaps(worldBounds))
            mask |= uint64_t(1) << i;
    return mask;
}

void ForwardPipeline::SubmitMesh(const Mesh& mesh, DirectX::XMMATRIX model,
                                  const std::vector<SubMat>& mats, bool transparent,
                                  const DirectX::XMMATRIX* prevModel, bool receiveDecals)
{
    using namespace DirectX;

    // Frustum cull using the mesh's object-space AABB transformed to world space.
    if (!m_frustum.TestAABB(mesh.GetBounds(), model))
    {
        m_lastCulled += mesh.GetSubMeshCount();
        return;
    }
    const uint32_t count = mesh.GetSubMeshCount();
    if (m_occlusion && m_occlusion->IsOccluded(Frustum::TransformAABB(mesh.GetBounds(), model)))
    {
        m_lastOccluded += count;
        return;
    }

    // Fallback sort depth for submeshes without bounds: the mesh origin.
    const XMMATRIX modelView = XMMatrixMultiply(model, m_view);
    const float originDepth = XMVectorGetZ(modelView.r[3]);

    uint32_t drawIdx = static_cast<uint32_t>(m_queuedDraws.size());
    m_queuedDraws.push_back({ &mesh, &mats });
    receiveDecals = receiveDecals && m_decals && m_decals->GetCount() > 0;

    const auto visible = [&](const AABB& worldBounds, uint32_t placements) {
        if (!m_frustum.TestAABB(worldBounds))
        {
            m_lastCulled += placements;
            return false;
        }
        if (m_occlusion && m_occlusion->IsOccluded(worldBounds))
        {
            m_lastOccluded += placements;
            return false;
        }
        return true;
    };
    const auto depthOf = [&](const AABB& bounds) {
        const XMFLOAT3 center = bounds.Center();
        return XMVectorGetZ(XMVector3Transform(XMLoadFloat3(&center), modelView));
    };
    // `bounds` are the item's in mesh space, `worldBounds` the same placed by `model`.
    const auto makeItem = [&](uint32_t i, const AABB& bounds, const AABB& worldBounds,
                              const XMMATRIX& itemModel, const XMMATRIX& itemPrevModel) {
        RenderItem item;
        item.model        = itemModel;
        item.prevModel    = itemPrevModel;
        item.meshIndex    = drawIdx;
        item.subMeshIndex = i;
        item.sortDepth    = bounds.IsValid() ? depthOf(bounds) : originDepth;
        item.firstInstance = 0;
        item.instanceCount = 0;
        item.decal        = mats[i].decal && !transparent;
        item.decalOrder   = mats[i].decalOrder;
        item.transparent  = !item.decal && (transparent || mats[i].alphaMode == AlphaMode::Transparent);
        item.decalMask    = 0;
        if (receiveDecals && !item.decal && !item.transparent)
            item.decalMask = DecalMaskFor(bounds.IsValid() ? worldBounds
                                                           : Frustum::TransformAABB(mesh.GetBounds(), model));
        return item;
    };

    enum ClusterView : uint8_t { OutOfView, Occluded, Partial, Inside };
    m_clusterView.clear();
    for (const AABB& bounds : mesh.GetInstanceClusters())
    {
        const AABB worldBounds = Frustum::TransformAABB(bounds, model);
        ClusterView view = Partial;
        if (!m_frustum.TestAABB(worldBounds))
            view = OutOfView;
        else if (m_occlusion && m_occlusion->IsOccluded(worldBounds))
            view = Occluded;
        else if (m_frustum.ContainsAABB(worldBounds))
            view = Inside;
        m_clusterView.push_back(view);
    }

    const XMMATRIX& previous = prevModel ? *prevModel : model;
    for (uint32_t i = 0; i < count; ++i)
    {
        const AABB& bounds = mesh.GetSubMeshBounds(i);
        const std::vector<MeshInstance>& instances = mesh.GetSubMeshInstances(i);
        AABB worldBounds;
        if (bounds.IsValid())
        {
            worldBounds = Frustum::TransformAABB(bounds, model);
            // A single submesh shares the mesh bounds tested above.
            if (count > 1 && !visible(worldBounds, (std::max)(1u, static_cast<uint32_t>(instances.size()))))
                continue;
        }
        if (instances.empty())
        {
            m_queue.Push(makeItem(i, bounds, worldBounds, model, previous));
            continue;
        }

        RenderItem group = makeItem(i, bounds, worldBounds, model, previous);
        const bool sorted = group.transparent || group.decal; // blended: one by one, in depth order
        group.firstInstance = static_cast<uint32_t>(m_instanceData.size());
        group.sortDepth     = FLT_MAX;
        for (const MeshInstanceRun& run : mesh.GetSubMeshInstanceRuns(i))
        {
            const uint8_t view = m_clusterView[run.cluster];
            if (view == OutOfView || view == Occluded)
            {
                (view == Occluded ? m_lastOccluded : m_lastCulled) += run.count;
                continue;
            }
            for (uint32_t k = run.first; k < run.first + run.count; ++k)
            {
                const MeshInstance& instance = instances[k];
                const AABB instanceBounds = Frustum::TransformAABB(instance.bounds, model);
                if (view == Partial && !m_frustum.TestAABB(instanceBounds))
                {
                    ++m_lastCulled;
                    continue;
                }
                if (m_occlusion && m_occlusion->IsOccluded(instanceBounds))
                {
                    ++m_lastOccluded;
                    continue;
                }
                const XMMATRIX local = XMLoadFloat4x4(&instance.transform);
                if (sorted)
                {
                    m_queue.Push(makeItem(i, instance.bounds, instanceBounds, local * model, local * previous));
                    continue;
                }
                // Flush fills in the material.
                m_instanceData.push_back(MakeInstance(local * model, local * previous,
                                                      receiveDecals ? DecalMaskFor(instanceBounds) : 0, 0));
                group.sortDepth = (std::min)(group.sortDepth, depthOf(instance.bounds));
            }
        }
        group.instanceCount = static_cast<uint32_t>(m_instanceData.size()) - group.firstInstance;
        if (group.instanceCount > 0)
            m_queue.Push(group);
    }
}

ForwardPipeline::MaterialData ForwardPipeline::BuildMaterial(const SubMat& mat) const
{
    MaterialData mc = {};
    mc.albedoTint       = { m_globalTint.x * mat.tint.x, m_globalTint.y * mat.tint.y,
                            m_globalTint.z * mat.tint.z };
    mc.roughnessScale   = mat.roughnessScale * m_globalRoughnessScale;
    mc.metallic         = m_globalMetallic; // texture value scales by the global override
    mc.debugShadow      = m_globalDebugShadow;
    mc.unlit = viewShading == ViewShading::Lit ? 0.0f : static_cast<float>(viewShading) + 1.0f;
    mc.alphaCutoff      = mat.alphaMode == AlphaMode::Cutout ? mat.alphaCutoff : 0.0f;
    mc.emissiveIntensity = mat.emissiveIntensity;
    mc.emissiveColor    = mat.emissiveColor;
    mc.workflow         = static_cast<float>(mat.workflow);
    mc.glossinessFactor = mat.glossinessFactor;
    mc.receiveShadows   = mat.receiveShadows ? 1.0f : 0.0f;
    mc.occlusionStrength = mat.occlusionStrength;
    float uvSets[SlotCount];
    for (uint32_t s = 0; s < SlotCount; ++s)
    {
        const SlotTransform& slot = mat.slots[s];
        mc.slotST[s] = { slot.scale[0], slot.scale[1], slot.offset[0], slot.offset[1] };
        uvSets[s] = static_cast<float>(slot.uvSet);
    }
    mc.slotUVA   = { uvSets[0], uvSets[1], uvSets[2], uvSets[3] };
    mc.slotUVB   = { uvSets[4], uvSets[5], uvSets[6], mat.detailNormalStrength };
    mc.slotFlags = { mat.occlusion ? 1.0f : 0.0f, mat.detailAlbedo ? 1.0f : 0.0f,
                     mat.detailNormal ? 1.0f : 0.0f, static_cast<float>(mat.occlusionChannel) };
    const float detailNeutral = (mat.detailAlbedoNeutral > 0.0f && mat.detailAlbedoNeutral <= 1.0f)
                                    ? mat.detailAlbedoNeutral
                                    : k_defaultDetailAlbedoNeutral;
    mc.tintParams = { static_cast<float>(mat.vertexTint),
                      static_cast<float>(mat.detailAlbedoBlend),
                      mat.detailAlbedoStrength,
                      1.0f / detailNeutral };
    const TerrainMat& terrain = mat.terrain;
    const bool isTerrain = mat.kind == MaterialKind::Terrain;
    if (isTerrain)
    {
        mc.terrainScale = { terrain.layerScale[0], terrain.layerScale[1],
                            terrain.layerScale[2], terrain.layerScale[3] };
        mc.terrainParams = { static_cast<float>(terrain.layerCount),
                             terrain.albedoAlphaIsRoughness ? 1.0f : 0.0f,
                             terrain.overlay ? terrain.overlayStrength : 0.0f,
                             static_cast<float>(terrain.overlayUVSet) };
        uint32_t layerUVSets = 0;
        for (uint32_t i = 0; i < k_maxTerrainLayers; ++i)
            layerUVSets |= uint32_t(terrain.layerUVSet[i]) << (2 * i);
        mc.terrainParams2 = { static_cast<float>(terrain.splatUVSet), static_cast<float>(layerUVSets), 0.0f, 0.0f };
        mc.terrainST = { terrain.splatUVScale[0], terrain.splatUVScale[1],
                         terrain.overlayUVScale[0], terrain.overlayUVScale[1] };
    }
    const uint32_t coatTexMask = (mat.clearcoatTex ? 1u : 0u) | (mat.clearcoatRoughnessTex ? 2u : 0u);
    const bool coatMaskFromAlpha = mat.alphaMode == AlphaMode::Opaque && mat.clearcoatMaskFromAlbedoAlpha;
    mc.clearcoat = { mat.clearcoat, mat.clearcoatRoughness,
                     coatMaskFromAlpha ? 1.0f : 0.0f, static_cast<float>(coatTexMask) };
    mc.clearcoatST[0] = { mat.clearcoatSlot.scale[0], mat.clearcoatSlot.scale[1],
                          mat.clearcoatSlot.offset[0], mat.clearcoatSlot.offset[1] };
    mc.clearcoatST[1] = { mat.clearcoatRoughnessSlot.scale[0], mat.clearcoatRoughnessSlot.scale[1],
                          mat.clearcoatRoughnessSlot.offset[0], mat.clearcoatRoughnessSlot.offset[1] };
    mc.clearcoatUV = { static_cast<float>(mat.clearcoatSlot.uvSet),
                       static_cast<float>(mat.clearcoatRoughnessSlot.uvSet), 0.0f, 0.0f };
    mc.extraParams = { mat.billboard ? 1.0f : 0.0f, mat.emissiveExposureWeight, mat.cabin ? 1.0f : 0.0f,
                       mat.water ? 1.0f : 0.0f };

    // In k_materialTextures order; null reads as zero. Terrain does not read the first three.
    const Texture2D* t[k_materialTextureCount] = {};
    static_assert(std::size(k_materialTextures) == k_materialTextureCount, "k_materialTextures lists every texture");
    t[0] = (mat.albedo || isTerrain ? mat.albedo : m_defaultWhite).get();
    t[1] = (mat.roughness || isTerrain ? mat.roughness : m_defaultWhite).get();
    t[2] = (mat.normal || isTerrain ? mat.normal : m_defaultNormal).get();
    t[3] = (mat.metallic ? mat.metallic : m_defaultBlack).get();
    t[4] = (mat.emissive ? mat.emissive : m_defaultBlack).get();
    t[5] = (mat.occlusion ? mat.occlusion : m_defaultWhite).get();
    // Detail maps are sampled only when present (SlotFlags.y/z): a white default
    // would brighten the albedo by the mid-grey normalisation factor.
    t[6] = mat.detailAlbedo.get();
    t[7] = mat.detailNormal.get();
    if (isTerrain)
    {
        for (uint32_t i = 0; i < k_maxTerrainLayers; ++i)
        {
            t[8 + i]  = (terrain.layerAlbedo[i] ? terrain.layerAlbedo[i] : m_defaultWhite).get();
            t[14 + i] = (terrain.layerNormal[i] ? terrain.layerNormal[i] : m_defaultNormal).get();
        }
        t[12] = (terrain.splat ? terrain.splat : m_defaultBlack).get();
        t[13] = (terrain.overlay ? terrain.overlay : m_defaultWhite).get();
    }
    t[18] = mat.clearcoatTex.get();
    t[19] = mat.clearcoatRoughnessTex.get();
    for (uint32_t i = 0; i < k_materialTextureCount; ++i)
        mc.textures[i] = TextureIndex(*m_device, t[i], i);
    return mc;
}

uint32_t ForwardPipeline::MaterialIndexOf(const SubMat& mat)
{
    const auto [entry, added] = m_materialOf.try_emplace(&mat, static_cast<uint32_t>(m_materials.size()));
    if (added)
        m_materials.push_back(BuildMaterial(mat));
    return entry->second;
}

void ForwardPipeline::GroupInstances()
{
    const std::vector<RenderItem>& items = m_queue.Items();

    // Candidates: opaque/cutout items, ordered so equal (mesh, submesh) form runs.
    m_candidates.clear();
    for (uint32_t i = 0; i < items.size(); ++i)
    {
        if (items[i].transparent || items[i].decal || items[i].instanceCount > 0)
            continue;
        const QueuedDraw& draw = m_queuedDraws[items[i].meshIndex];
        m_candidates.push_back({ draw.mesh, &(*draw.mats)[items[i].subMeshIndex],
                                 items[i].subMeshIndex, i, 0 });
    }
    if (m_candidates.size() < k_minInstanceGroup)
        return;
    std::sort(m_candidates.begin(), m_candidates.end(),
        [](const InstanceCandidate& a, const InstanceCandidate& b) {
            if (a.mesh != b.mesh) return std::less<const Mesh*>()(a.mesh, b.mesh);
            if (a.subMesh != b.subMesh) return a.subMesh < b.subMesh;
            if (a.mat != b.mat) return std::less<const SubMat*>()(a.mat, b.mat);
            return a.item < b.item;
        });

    for (size_t runBegin = 0; runBegin < m_candidates.size();)
    {
        size_t runEnd = runBegin + 1;
        while (runEnd < m_candidates.size() && m_candidates[runEnd].mesh == m_candidates[runBegin].mesh &&
               m_candidates[runEnd].subMesh == m_candidates[runBegin].subMesh)
            ++runEnd;
        if (runEnd - runBegin < k_minInstanceGroup)
        {
            runBegin = runEnd;
            continue;
        }

        // Every placement has its own SubMat; equal ones within the run share the first one's material.
        const auto sameMaterial = [this](const InstanceCandidate& a, const InstanceCandidate& b) {
            return a.material == b.material ||
                   (a.mat->alphaMode == b.mat->alphaMode && a.mat->kind == b.mat->kind &&
                    std::memcmp(&m_materials[a.material], &m_materials[b.material], sizeof(MaterialData)) == 0);
        };
        for (size_t c = runBegin; c < runEnd; ++c)
        {
            InstanceCandidate& candidate = m_candidates[c];
            if (c > runBegin && candidate.mat == m_candidates[c - 1].mat)
            {
                candidate.material = m_candidates[c - 1].material;
                continue;
            }
            candidate.material = MaterialIndexOf(*candidate.mat);
            for (size_t other = runBegin; other < c; ++other)
                if (sameMaterial(m_candidates[other], candidate))
                {
                    candidate.material = m_candidates[other].material;
                    break;
                }
        }
        std::sort(m_candidates.begin() + runBegin, m_candidates.begin() + runEnd,
            [](const InstanceCandidate& a, const InstanceCandidate& b) {
                return a.material != b.material ? a.material < b.material : a.item < b.item;
            });

        for (size_t groupBegin = runBegin; groupBegin < runEnd;)
        {
            const InstanceCandidate& first = m_candidates[groupBegin];
            size_t groupEnd = groupBegin + 1;
            while (groupEnd < runEnd && m_candidates[groupEnd].material == first.material)
                ++groupEnd;
            if (groupEnd - groupBegin >= k_minInstanceGroup)
            {
                DrawItem draw = { first.mesh, first.subMesh, static_cast<uint32_t>(m_instanceData.size()),
                                  static_cast<uint32_t>(groupEnd - groupBegin), StateOf(first.mat->alphaMode, false),
                                  first.mat->kind, items[first.item].sortDepth };
                for (size_t c = groupBegin; c < groupEnd; ++c)
                {
                    const RenderItem& item = items[m_candidates[c].item];
                    m_instanceData.push_back(MakeInstance(item.model, item.prevModel, item.decalMask, first.material));
                    m_instanced[m_candidates[c].item] = 1;
                    draw.depth = (std::min)(draw.depth, item.sortDepth);
                }
                m_draws.push_back(draw);
                ++m_lastInstancedDraws;
                m_lastInstancedItems += draw.count;
            }
            groupBegin = groupEnd;
        }
        runBegin = runEnd;
    }

    // Front-to-back by each group's nearest member, like the sorted opaque path.
    std::sort(m_draws.begin(), m_draws.end(), [](const DrawItem& a, const DrawItem& b) { return a.depth < b.depth; });
}

void ForwardPipeline::Flush()
{
    m_queue.Sort();
    const std::vector<RenderItem>& items = m_queue.Items();
    m_materials.clear();
    m_materialOf.clear();
    m_draws.clear();
    m_instanced.assign(items.size(), 0);
    GroupInstances();
    for (size_t i = 0; i < items.size(); ++i)
    {
        if (m_instanced[i])
            continue;
        const RenderItem& item = items[i];
        const QueuedDraw& queued = m_queuedDraws[item.meshIndex];
        const SubMat& mat = (*queued.mats)[item.subMeshIndex];
        const uint32_t material = MaterialIndexOf(mat);
        DrawItem draw = { queued.mesh, item.subMeshIndex, static_cast<uint32_t>(m_instanceData.size()), 1,
                          item.transparent ? DrawState::Transparent : StateOf(mat.alphaMode, item.decal), mat.kind,
                          item.sortDepth };
        if (item.instanceCount > 0)
        {
            draw.firstInstance = item.firstInstance;
            draw.count         = item.instanceCount;
            for (uint32_t k = 0; k < draw.count; ++k)
                m_instanceData[draw.firstInstance + k].materialIndex = material;
            ++m_lastInstancedDraws;
            m_lastInstancedItems += draw.count;
        }
        else
            m_instanceData.push_back(MakeInstance(item.model, item.prevModel, item.decalMask, material));
        m_draws.push_back(draw);
    }
    m_queue.Clear();
    m_queuedDraws.clear();
    m_lastDrawCalls += static_cast<uint32_t>(m_draws.size());
    if (m_draws.empty())
        return;
    m_arguments.clear();
    for (const DrawItem& draw : m_draws)
        m_arguments.push_back(draw.mesh->GetDrawArguments(draw.subMesh, draw.count, draw.firstInstance));
    m_drawArguments = m_device->Upload(m_arguments.data(), m_arguments.size() * sizeof(Rhi::DrawArguments), Rhi::Usage::Indirect);
    m_drawBindings  = DrawBindings(m_instanceData.data(), m_instanceData.size(), m_materials.data(), m_materials.size());
    m_instanceData.clear();
    DrawQueued();
}

void ForwardPipeline::DrawQueued()
{
    if (m_draws.empty())
        return;
    Rhi::CommandList& commands = m_device->Commands();
    commands.SetBindings(m_drawBindings);
    // Neighbours with the same pipeline and buffers go out in one call, in order.
    const Rhi::GeometryChunk* bound = nullptr;
    for (size_t first = 0; first < m_draws.size();)
    {
        const DrawItem& draw = m_draws[first];
        const Rhi::GeometryChunk* chunk = draw.mesh->GetChunk(draw.subMesh);
        size_t end = first + 1;
        while (end < m_draws.size() && m_draws[end].state == draw.state && m_draws[end].kind == draw.kind &&
               m_draws[end].mesh->GetChunk(m_draws[end].subMesh) == chunk)
            ++end;
        const Rhi::BufferSlice arguments = { m_drawArguments.buffer, m_drawArguments.offset + first * sizeof(Rhi::DrawArguments),
                                             (end - first) * sizeof(Rhi::DrawArguments) };
        first = end;
        if (m_stage == Stage::Prepass && draw.state != DrawState::Opaque && draw.state != DrawState::Cutout)
            continue; // blended: for the lit pass
        SetPipeline(draw.state, draw.kind);
        if (chunk != bound)
            chunk->Bind(commands, /*positionOnly=*/false);
        bound = chunk;
        commands.DrawIndexedIndirect(arguments);
    }
}

void ForwardPipeline::SetGlobalMaterialParams(DirectX::XMFLOAT3 tint, float roughnessScale,
                                              float metallic, float debugShadow)
{
    m_globalTint = tint;
    m_globalRoughnessScale = roughnessScale;
    m_globalMetallic = metallic;
    m_globalDebugShadow = debugShadow;
}

ForwardPipeline::MaterialData ForwardPipeline::ShapeMaterial(
    const SubMat& mat, DirectX::XMFLOAT3 tint, float roughnessScale, float metallic, float emissiveIntensity,
    DirectX::XMFLOAT3 emissiveColor) const
{
    // Slot transforms, occlusion, detail, vertex tint, terrain, clearcoat and billboard keep
    // their neutral defaults.
    MaterialData mc = {};
    mc.albedoTint     = tint;
    mc.roughnessScale = roughnessScale;
    mc.metallic       = metallic;
    mc.unlit = viewShading == ViewShading::Lit ? 0.0f : static_cast<float>(viewShading) + 1.0f;
    mc.emissiveIntensity = emissiveIntensity;
    mc.emissiveColor  = emissiveColor;
    mc.receiveShadows = 1.0f;
    mc.extraParams = { 0.0f, ToneMap::k_defaultEmissiveExposureWeight, 0.0f, 0.0f };
    const AssetHandle<Texture2D>* const maps[][2] = { { &mat.albedo, &m_defaultWhite },
                                                      { &mat.roughness, &m_defaultWhite },
                                                      { &mat.normal, &m_defaultNormal },
                                                      { &mat.metallic, &m_defaultBlack },
                                                      { &mat.emissive, &m_defaultBlack } };
    for (uint32_t i = 0; i < std::size(maps); ++i)
        mc.textures[i] = TextureIndex(*m_device, (*maps[i][0] ? *maps[i][0] : *maps[i][1]).get(), i);
    return mc;
}

void ForwardPipeline::DrawShape(const Rhi::Geometry& shape, const MaterialData& material, DirectX::FXMMATRIX model,
                                const DirectX::XMMATRIX* prevModel, uint64_t decalMask,
                                const PlanarReflection* reflection)
{
    const InstanceData instance = MakeInstance(model, prevModel ? *prevModel : model, decalMask, 0);
    Rhi::Bindings bindings = DrawBindings(&instance, 1, &material, 1);
    if (reflection)
    {
        PlanarReflectionCBData planar = {};
        DirectX::XMStoreFloat4x4(&planar.reflectionViewProj, reflection->viewProj);
        planar.planeY         = reflection->planeY;
        planar.planarStrength = reflection->strength;
        planar.planarEnabled  = 1.0f;
        bindings.Constants(7, m_device->Constants(planar)).Texture(12, reflection->image);
    }
    Rhi::CommandList& commands = m_device->Commands();
    SetPipeline(DrawState::Opaque, MaterialKind::Standard);
    commands.SetBindings(bindings);
    shape.Draw(commands, shape.IndexCount(), 1, 0, /*positionOnly=*/false);
}

void ForwardPipeline::DrawSphere(DirectX::XMFLOAT3 position, float radius, DirectX::XMFLOAT3 tint,
                                 const DirectX::XMMATRIX* prevModel)
{
    using namespace DirectX;
    DrawShape(*m_sphere, ShapeMaterial({}, tint, 0.7f, 0.0f),
              XMMatrixScaling(radius, radius, radius) * XMMatrixTranslation(position.x, position.y, position.z),
              prevModel, 0);
}

void ForwardPipeline::DrawPBRSphere(DirectX::XMFLOAT3 position, float radius,
                                    const SubMat& mat, float metallic, float roughnessScale,
                                    DirectX::XMFLOAT3 tint, float emissiveIntensity,
                                    DirectX::XMFLOAT3 emissiveColor,
                                    const DirectX::XMMATRIX* prevModel)
{
    using namespace DirectX;
    DrawShape(*m_sphere, ShapeMaterial(mat, tint, roughnessScale, metallic, emissiveIntensity, emissiveColor),
              XMMatrixScaling(radius, radius, radius) * XMMatrixTranslation(position.x, position.y, position.z),
              prevModel, DecalMaskFor(AABB::FromCenterExtents(position, { radius, radius, radius })));
}

void ForwardPipeline::DrawPBRPlane(DirectX::XMFLOAT3 center, float halfSizeX, float halfSizeZ,
                                   const SubMat& mat, float metallic, float roughnessScale,
                                   DirectX::XMFLOAT3 tint, float emissiveIntensity,
                                   DirectX::XMFLOAT3 emissiveColor,
                                   const DirectX::XMMATRIX* prevModel, const PlanarReflection* reflection)
{
    using namespace DirectX;
    DrawShape(*m_plane, ShapeMaterial(mat, tint, roughnessScale, metallic, emissiveIntensity, emissiveColor),
              XMMatrixScaling(halfSizeX, 1.0f, halfSizeZ) * XMMatrixTranslation(center.x, center.y, center.z),
              prevModel, DecalMaskFor(AABB::FromCenterExtents(center, { halfSizeX, 0.0f, halfSizeZ })), reflection);
}

void ForwardPipeline::SetFlat(const Rhi::PipelinePtr& pipeline, const InstanceData* instances, size_t count,
                              DirectX::XMFLOAT3 color)
{
    MaterialData mc = {}; // unlit reads no texture
    mc.albedoTint = color; mc.roughnessScale = 1.0f; mc.unlit = 1.0f;
    SetPipeline(pipeline);
    m_device->Commands().SetBindings(DrawBindings(instances, count, &mc, 1));
}

void ForwardPipeline::DrawLineShape(const Rhi::Geometry& shape, DirectX::FXMMATRIX world, DirectX::XMFLOAT3 color)
{
    const InstanceData instance = MakeInstance(world, world, 0, 0);
    SetFlat(m_linePipelines[m_motion ? 1 : 0], &instance, 1, color);
    shape.Draw(m_device->Commands(), shape.IndexCount(), 1, 0, /*positionOnly=*/false);
}

void ForwardPipeline::DrawWireSphere(DirectX::XMFLOAT3 position, float radius, DirectX::XMFLOAT3 color)
{
    using namespace DirectX;
    DrawLineShape(*m_wireSphere,
                  XMMatrixScaling(radius, radius, radius) * XMMatrixTranslation(position.x, position.y, position.z), color);
}

void ForwardPipeline::DrawWireBox(DirectX::XMMATRIX world, DirectX::XMFLOAT3 color)
{
    DrawLineShape(*m_wireBox, world, color);
}

void ForwardPipeline::DrawWireMesh(const Mesh& mesh, DirectX::XMMATRIX world, DirectX::XMFLOAT3 color)
{
    // The object itself, then the placements of its instanced submeshes.
    std::vector<InstanceData> instances = { MakeInstance(world, world, 0, 0) };
    for (uint32_t i = 0; i < mesh.GetSubMeshCount(); ++i)
        if (mesh.GetSubMeshAlphaMode(i) == AlphaMode::Opaque)
            for (const MeshInstance& instance : mesh.GetSubMeshInstances(i))
            {
                const DirectX::XMMATRIX placed = DirectX::XMLoadFloat4x4(&instance.transform) * world;
                instances.push_back(MakeInstance(placed, placed, 0, 0));
            }
    SetFlat(m_wireOverlayPipelines[m_motion ? 1 : 0], instances.data(), instances.size(), color);
    uint32_t next = 1;
    for (uint32_t i = 0; i < mesh.GetSubMeshCount(); ++i)
    {
        if (mesh.GetSubMeshAlphaMode(i) != AlphaMode::Opaque)
            continue;
        const uint32_t placements = static_cast<uint32_t>(mesh.GetSubMeshInstances(i).size());
        mesh.DrawSubMesh(m_device->Commands(), i, (std::max)(placements, 1u), placements ? next : 0, /*positionOnly=*/false);
        next += placements;
    }
}

void ForwardPipeline::DrawLine(DirectX::XMFLOAT3 from, DirectX::XMFLOAT3 to, DirectX::XMFLOAT3 color)
{
    DrawLines({ from, to }, color);
}

void ForwardPipeline::DrawLines(const std::vector<DirectX::XMFLOAT3>& points, DirectX::XMFLOAT3 color)
{
    const size_t count = points.size() & ~size_t(1);
    if (count == 0)
        return;
    m_linePositions.resize(count);
    for (size_t i = 0; i < count; ++i)
        m_linePositions[i] = { points[i].x, points[i].y, points[i].z };
    if (m_lineAttrs.size() < count)
        m_lineAttrs.resize(count); // neutral
    const InstanceData instance = MakeInstance(DirectX::XMMatrixIdentity(), DirectX::XMMatrixIdentity(), 0, 0);
    SetFlat(m_linePipelines[m_motion ? 1 : 0], &instance, 1, color);
    Rhi::CommandList& commands = m_device->Commands();
    commands.SetVertexBuffer(0, m_device->Upload(m_linePositions.data(), count * sizeof(MeshVertexPos), Rhi::Usage::Vertex));
    commands.SetVertexBuffer(1, m_device->Upload(m_lineAttrs.data(), count * sizeof(MeshVertexAttrs), Rhi::Usage::Vertex));
    commands.Draw(static_cast<uint32_t>(count));
}

} // namespace SE
