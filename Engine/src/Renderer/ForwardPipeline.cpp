#include "Engine/Renderer/ForwardPipeline.h"
#include "Engine/Core/Logger.h"
#include "Engine/Renderer/DecalRenderer.h"
#include "Engine/Renderer/PrimitiveMesh.h"
#include <algorithm>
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

// MaterialBinding::textures order: shader register and whether the sRGB view binds.
struct MaterialTextureSlot { uint32_t reg; bool srgb; };
constexpr MaterialTextureSlot k_materialTextureSlots[] = {
    { 0, true }, { 1, false }, { 2, false }, { 7, false }, { 9, true }, { 13, false },
    { 14, true }, { 15, false },                                         // detail albedo, normal
    { 16, true }, { 17, true }, { 18, true }, { 19, true },              // terrain layer albedo A-D
    { 20, false }, { 21, true },                                         // terrain splat, overlay
    { 22, false }, { 23, false }, { 24, false }, { 25, false },          // terrain layer normal A-D
    { 26, false }, { 27, false },                                        // clearcoat, coat roughness
};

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
        m_sphereVB.Create(device, verts.data(), verts.size());
        m_sphereIB.Create(device, idx.data(), static_cast<uint32_t>(idx.size()));
    }
    {
        std::vector<MeshVertex> verts;
        std::vector<uint32_t>   idx;
        BuildWireSphere(32, verts, idx);
        m_wireSphereVB.Create(device, verts.data(), verts.size());
        m_wireSphereIB.Create(device, idx.data(), static_cast<uint32_t>(idx.size()));
    }
    {
        std::vector<MeshVertex> verts;
        std::vector<uint32_t>   idx;
        BuildWireAABB(verts, idx);
        m_wireAABBVB.Create(device, verts.data(), verts.size());
        m_wireAABBIB.Create(device, idx.data(), static_cast<uint32_t>(idx.size()));
    }
    {
        std::vector<MeshVertex> verts;
        std::vector<uint32_t>   idx;
        BuildPlaneMesh(4.0f, verts, idx);  // UV tiled 4x over the unit quad
        m_planeVB.Create(device, verts.data(), verts.size());
        m_planeIB.Create(device, idx.data(), static_cast<uint32_t>(idx.size()));
    }

    m_defaultWhite  = assets.GetDefaultWhite();
    m_defaultBlack  = assets.GetDefaultBlack();
    m_defaultNormal = assets.GetDefaultNormal();

    return true;
}

void ForwardPipeline::Begin(Rhi::Device& device, DirectX::XMMATRIX view, DirectX::XMMATRIX proj,
                            const Rhi::Bindings& lighting, bool motion, const float* clipPlaneY)
{
    m_device   = &device;
    m_motion   = motion;
    m_twoSided = clipPlaneY != nullptr;
    m_view = view;
    m_proj = proj;
    // Zero-velocity defaults; SetTemporalMatrices() overrides for TAA frames.
    m_viewProjNoJitter = DirectX::XMMatrixMultiply(view, proj);
    m_prevViewProj     = m_viewProjNoJitter;
    m_frustum.ExtractFromVP(DirectX::XMMatrixMultiply(view, proj));
    m_queue.Clear();
    m_queuedDraws.clear();
    m_lastDrawCalls = 0;
    m_lastCulled = 0;
    m_lastInstancedDraws = 0;
    m_lastInstancedItems = 0;

    ForwardShadowCBData frame = {
        static_cast<float>(m_cutoutFrameIndex), m_cutoutDitherWidth, m_preExposure, m_envDecode,
        ToneMap::SelfLitRefExposure(), { 0.0f, 0.0f, 0.0f } };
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

Rhi::BufferSlice ForwardPipeline::TransformConstants(DirectX::FXMMATRIX model, DirectX::CXMMATRIX prevModel,
                                                     uint64_t decalMask, const uint32_t* instanceBase)
{
    using namespace DirectX;
    TransformCBData cb = {};
    XMStoreFloat4x4(&cb.model,            model);
    XMStoreFloat4x4(&cb.view,             m_view);
    XMStoreFloat4x4(&cb.projection,       m_proj);
    XMStoreFloat4x4(&cb.prevModel,        prevModel);
    XMStoreFloat4x4(&cb.viewProjNoJitter, m_viewProjNoJitter);
    XMStoreFloat4x4(&cb.prevViewProj,     m_prevViewProj);
    if (instanceBase)
    {
        cb.instanceBase = *instanceBase;
        cb.useInstances = 1;
    }
    cb.decalMask[0] = static_cast<uint32_t>(decalMask);
    cb.decalMask[1] = static_cast<uint32_t>(decalMask >> 32);
    return m_device->Constants(cb);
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

    // Fallback sort depth for submeshes without bounds: the mesh origin.
    const XMMATRIX modelView = XMMatrixMultiply(model, m_view);
    const float originDepth = XMVectorGetZ(modelView.r[3]);

    uint32_t drawIdx = static_cast<uint32_t>(m_queuedDraws.size());
    m_queuedDraws.push_back({ &mesh, &mats });
    receiveDecals = receiveDecals && m_decals && m_decals->GetCount() > 0;

    const uint32_t count = mesh.GetSubMeshCount();
    for (uint32_t i = 0; i < count; ++i)
    {
        float depth = originDepth;
        const AABB& bounds = mesh.GetSubMeshBounds(i);
        AABB worldBounds;
        if (bounds.IsValid())
        {
            worldBounds = Frustum::TransformAABB(bounds, model);
            // A single submesh shares the mesh bounds tested above.
            if (count > 1 && !m_frustum.TestAABB(worldBounds))
            {
                ++m_lastCulled;
                continue;
            }
            const XMFLOAT3 center = bounds.Center();
            depth = XMVectorGetZ(XMVector3Transform(XMLoadFloat3(&center), modelView));
        }

        RenderItem item;
        item.model        = model;
        item.prevModel    = prevModel ? *prevModel : model;
        item.meshIndex    = drawIdx;
        item.subMeshIndex = i;
        item.sortDepth    = depth;
        item.decal        = mats[i].decal && !transparent;
        item.decalOrder   = mats[i].decalOrder;
        item.transparent  = !item.decal && (transparent || mats[i].alphaMode == AlphaMode::Transparent);
        item.decalMask    = 0;
        if (receiveDecals && !item.decal && !item.transparent)
            item.decalMask = DecalMaskFor(bounds.IsValid() ? worldBounds
                                                           : Frustum::TransformAABB(mesh.GetBounds(), model));
        m_queue.Push(item);
    }
}

bool ForwardPipeline::MaterialBinding::operator==(const MaterialBinding& other) const
{
    return alphaMode == other.alphaMode && kind == other.kind && decal == other.decal &&
           std::memcmp(textures, other.textures, sizeof(textures)) == 0 &&
           std::memcmp(&cb, &other.cb, sizeof(cb)) == 0;
}

// Every draw must initialize MaterialCB. Leaving opaque draws untouched
// carries zero/stale parameters, which collapses roughness to 0.04 and can
// also leak alpha, emissive, metallic, or debug state from a previous draw.
void ForwardPipeline::BuildMaterialBinding(const SubMat& mat, MaterialBinding& out) const
{
    MaterialParamsCBData& mc = out.cb;
    mc = {};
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
        mc.terrainParams2 = { static_cast<float>(terrain.splatUVSet), 0.0f, 0.0f, 0.0f };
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
    mc.extraParams = { mat.billboard ? 1.0f : 0.0f, mat.emissiveExposureWeight, 0.0f, 0.0f };

    // In k_materialTextureSlots order; null leaves the register reading zero. Terrain does not
    // read the first three.
    const Texture2D** t = out.textures;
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
    for (uint32_t i = 0; i < k_maxTerrainLayers; ++i)
    {
        t[8 + i]  = isTerrain ? (terrain.layerAlbedo[i] ? terrain.layerAlbedo[i] : m_defaultWhite).get() : nullptr;
        t[14 + i] = isTerrain ? (terrain.layerNormal[i] ? terrain.layerNormal[i] : m_defaultNormal).get() : nullptr;
    }
    t[12] = isTerrain ? (terrain.splat ? terrain.splat : m_defaultBlack).get() : nullptr;
    t[13] = isTerrain ? (terrain.overlay ? terrain.overlay : m_defaultWhite).get() : nullptr;
    t[18] = mat.clearcoatTex.get();
    t[19] = mat.clearcoatRoughnessTex.get();
    out.alphaMode = mat.alphaMode;
    out.kind = mat.kind;
    out.decal = mat.decal;
}

void ForwardPipeline::AddMaterial(Rhi::Device& device, Rhi::Bindings& bindings, const MaterialBinding& binding)
{
    static_assert(std::size(k_materialTextureSlots) == k_materialTextureCount,
                  "k_materialTextureSlots must list every MaterialBinding texture");
    bindings.Constants(3, device.Constants(binding.cb));
    for (uint32_t i = 0; i < k_materialTextureCount; ++i)
        if (const Texture2D* texture = binding.textures[i])
            bindings.Texture(k_materialTextureSlots[i].reg,
                             k_materialTextureSlots[i].srgb ? texture->SrgbView() : texture->View());
}

void ForwardPipeline::DrawInstancedGroups()
{
    using namespace DirectX;
    const std::vector<RenderItem>& items = m_queue.Items();
    m_instanced.assign(items.size(), 0);

    // Candidates: opaque/cutout items, ordered so equal (mesh, submesh) form runs.
    m_candidates.clear();
    for (uint32_t i = 0; i < items.size(); ++i)
    {
        if (items[i].transparent || items[i].decal)
            continue;
        const QueuedDraw& draw = m_queuedDraws[items[i].meshIndex];
        m_candidates.push_back({ draw.mesh, &(*draw.mats)[items[i].subMeshIndex],
                                 items[i].subMeshIndex, i, 0 });
    }
    if (m_candidates.size() < k_minInstanceGroup)
        return;
    const auto sameSubMesh = [](const InstanceCandidate& a, const InstanceCandidate& b) {
        return a.mesh == b.mesh && a.subMesh == b.subMesh;
    };
    std::sort(m_candidates.begin(), m_candidates.end(),
        [](const InstanceCandidate& a, const InstanceCandidate& b) {
            if (a.mesh != b.mesh) return std::less<const Mesh*>()(a.mesh, b.mesh);
            if (a.subMesh != b.subMesh) return a.subMesh < b.subMesh;
            if (a.mat != b.mat) return std::less<const SubMat*>()(a.mat, b.mat);
            return a.item < b.item;
        });

    m_bindings.clear();
    m_groups.clear();
    m_instanceData.clear();
    for (size_t runBegin = 0; runBegin < m_candidates.size();)
    {
        size_t runEnd = runBegin + 1;
        while (runEnd < m_candidates.size() && sameSubMesh(m_candidates[runEnd], m_candidates[runBegin]))
            ++runEnd;
        if (runEnd - runBegin < k_minInstanceGroup)
        {
            runBegin = runEnd;
            continue;
        }

        // Bindings are compared only within this (mesh, submesh) run; candidates
        // sharing a SubMat share its binding without rebuilding it.
        const uint32_t runBindings = static_cast<uint32_t>(m_bindings.size());
        for (size_t c = runBegin; c < runEnd; ++c)
        {
            InstanceCandidate& candidate = m_candidates[c];
            if (c > runBegin && candidate.mat == m_candidates[c - 1].mat)
            {
                candidate.binding = m_candidates[c - 1].binding;
                continue;
            }
            m_bindings.emplace_back();
            BuildMaterialBinding(*candidate.mat, m_bindings.back());
            candidate.binding = static_cast<uint32_t>(m_bindings.size() - 1);
            for (uint32_t b = runBindings; b + 1 < m_bindings.size(); ++b)
                if (m_bindings[b] == m_bindings.back())
                {
                    candidate.binding = b;
                    m_bindings.pop_back();
                    break;
                }
        }
        std::sort(m_candidates.begin() + runBegin, m_candidates.begin() + runEnd,
            [](const InstanceCandidate& a, const InstanceCandidate& b) {
                return a.binding != b.binding ? a.binding < b.binding : a.item < b.item;
            });

        for (size_t groupBegin = runBegin; groupBegin < runEnd;)
        {
            size_t groupEnd = groupBegin + 1;
            while (groupEnd < runEnd && m_candidates[groupEnd].binding == m_candidates[groupBegin].binding)
                ++groupEnd;
            if (groupEnd - groupBegin >= k_minInstanceGroup)
            {
                InstanceGroup group;
                group.firstInstance = static_cast<uint32_t>(m_instanceData.size());
                group.count         = static_cast<uint32_t>(groupEnd - groupBegin);
                group.item          = m_candidates[groupBegin].item;
                group.binding       = m_candidates[groupBegin].binding;
                group.depth         = items[group.item].sortDepth;
                group.decalMask     = 0;
                for (size_t c = groupBegin; c < groupEnd; ++c)
                {
                    const RenderItem& item = items[m_candidates[c].item];
                    InstanceData data;
                    XMStoreFloat4x4(&data.model, item.model);
                    XMStoreFloat4x4(&data.prevModel, item.prevModel);
                    m_instanceData.push_back(data);
                    m_instanced[m_candidates[c].item] = 1;
                    group.depth = (std::min)(group.depth, item.sortDepth);
                    group.decalMask |= item.decalMask;
                }
                m_groups.push_back(group);
            }
            groupBegin = groupEnd;
        }
        runBegin = runEnd;
    }
    if (m_groups.empty())
        return;
    const Rhi::BufferSlice instances = m_device->Upload(m_instanceData.data(), m_instanceData.size() * sizeof(InstanceData),
                                                        Rhi::Usage::ShaderRead, sizeof(InstanceData));

    // Front-to-back by each group's nearest member, like the sorted opaque path.
    std::sort(m_groups.begin(), m_groups.end(),
        [](const InstanceGroup& a, const InstanceGroup& b) { return a.depth < b.depth; });
    for (const InstanceGroup& group : m_groups)
    {
        const MaterialBinding& binding = m_bindings[group.binding];
        const RenderItem& item = items[group.item];
        SetPipeline(StateOf(binding.alphaMode, binding.decal), binding.kind);
        Rhi::Bindings bindings;
        bindings.Constants(0, TransformConstants(XMMatrixIdentity(), XMMatrixIdentity(), group.decalMask, &group.firstInstance))
            .Buffer(29, instances);
        AddMaterial(*m_device, bindings, binding);
        m_device->Commands().SetBindings(bindings);
        m_queuedDraws[item.meshIndex].mesh->DrawSubMesh(m_device->Commands(), item.subMeshIndex, group.count, 0,
                                                        /*positionOnly=*/false);
        ++m_lastDrawCalls;
        ++m_lastInstancedDraws;
        m_lastInstancedItems += group.count;
    }
}

void ForwardPipeline::Flush()
{
    m_queue.Sort();
    DrawInstancedGroups();

    MaterialBinding binding;
    const std::vector<RenderItem>& items = m_queue.Items();
    for (size_t i = 0; i < items.size(); ++i)
    {
        if (m_instanced[i])
            continue;
        const RenderItem& item = items[i];
        const QueuedDraw& draw = m_queuedDraws[item.meshIndex];
        const SubMat& mat = (*draw.mats)[item.subMeshIndex];

        SetPipeline(StateOf(mat.alphaMode, item.decal), mat.kind);
        BuildMaterialBinding(mat, binding);
        Rhi::Bindings bindings;
        bindings.Constants(0, TransformConstants(item.model, item.prevModel, item.decalMask));
        AddMaterial(*m_device, bindings, binding);
        m_device->Commands().SetBindings(bindings);
        draw.mesh->DrawSubMesh(m_device->Commands(), item.subMeshIndex, 1, 0, /*positionOnly=*/false);
        ++m_lastDrawCalls;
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

ForwardPipeline::MaterialParamsCBData ForwardPipeline::ShapeMaterial(
    DirectX::XMFLOAT3 tint, float roughnessScale, float metallic, float emissiveIntensity,
    DirectX::XMFLOAT3 emissiveColor) const
{
    // Slot transforms, occlusion, detail, vertex tint, terrain, clearcoat and billboard keep
    // their neutral defaults.
    MaterialParamsCBData mc = {};
    mc.albedoTint     = tint;
    mc.roughnessScale = roughnessScale;
    mc.metallic       = metallic;
    mc.unlit = viewShading == ViewShading::Lit ? 0.0f : static_cast<float>(viewShading) + 1.0f;
    mc.emissiveIntensity = emissiveIntensity;
    mc.emissiveColor  = emissiveColor;
    mc.receiveShadows = 1.0f;
    mc.extraParams = { 0.0f, ToneMap::k_defaultEmissiveExposureWeight, 0.0f, 0.0f };
    return mc;
}

void ForwardPipeline::DrawShape(const SplitMeshVB& vertices, const IndexBuffer& indices, const SubMat& mat,
                                const MaterialParamsCBData& params, DirectX::FXMMATRIX model,
                                const DirectX::XMMATRIX* prevModel, uint64_t decalMask,
                                const PlanarReflection* reflection)
{
    const auto or_ = [](const AssetHandle<Texture2D>& texture, const AssetHandle<Texture2D>& fallback) -> const Texture2D& {
        return texture ? *texture : *fallback;
    };
    Rhi::Bindings bindings;
    bindings.Constants(0, TransformConstants(model, prevModel ? *prevModel : model, decalMask))
        .Constants(3, m_device->Constants(params))
        .Texture(0, or_(mat.albedo, m_defaultWhite).SrgbView())
        .Texture(1, or_(mat.roughness, m_defaultWhite).View())
        .Texture(2, or_(mat.normal, m_defaultNormal).View())
        .Texture(7, or_(mat.metallic, m_defaultBlack).View())
        .Texture(9, or_(mat.emissive, m_defaultBlack).SrgbView());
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
    commands.SetVertexBuffer(0, vertices.pos.Slice());
    commands.SetVertexBuffer(1, vertices.attr.Slice());
    commands.SetIndexBuffer(indices.Slice(), Rhi::Format::R32_UInt);
    commands.DrawIndexed(indices.GetCount());
}

void ForwardPipeline::DrawSphere(DirectX::XMFLOAT3 position, float radius, DirectX::XMFLOAT3 tint,
                                 const DirectX::XMMATRIX* prevModel)
{
    using namespace DirectX;
    DrawShape(m_sphereVB, m_sphereIB, {}, ShapeMaterial(tint, 0.7f, 0.0f),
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
    DrawShape(m_sphereVB, m_sphereIB, mat, ShapeMaterial(tint, roughnessScale, metallic, emissiveIntensity, emissiveColor),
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
    DrawShape(m_planeVB, m_planeIB, mat, ShapeMaterial(tint, roughnessScale, metallic, emissiveIntensity, emissiveColor),
              XMMatrixScaling(halfSizeX, 1.0f, halfSizeZ) * XMMatrixTranslation(center.x, center.y, center.z),
              prevModel, DecalMaskFor(AABB::FromCenterExtents(center, { halfSizeX, 0.0f, halfSizeZ })), reflection);
}

void ForwardPipeline::SetFlat(const Rhi::PipelinePtr& pipeline, DirectX::FXMMATRIX world, DirectX::XMFLOAT3 color)
{
    MaterialParamsCBData mc = {};
    mc.albedoTint = color; mc.roughnessScale = 1.0f; mc.unlit = 1.0f;
    SetPipeline(pipeline);
    m_device->Commands().SetBindings(Rhi::Bindings()
                                         .Constants(0, TransformConstants(world, world, 0))
                                         .Constants(3, m_device->Constants(mc))
                                         .Texture(0, m_defaultWhite->SrgbView())
                                         .Texture(1, m_defaultWhite->View())
                                         .Texture(2, m_defaultNormal->View())
                                         .Texture(7, m_defaultBlack->View())
                                         .Texture(9, m_defaultBlack->SrgbView()));
}

void ForwardPipeline::DrawLines(const SplitMeshVB& vertices, const IndexBuffer& indices, uint32_t indexCount,
                                DirectX::FXMMATRIX world, DirectX::XMFLOAT3 color)
{
    SetFlat(m_linePipelines[m_motion ? 1 : 0], world, color);
    Rhi::CommandList& commands = m_device->Commands();
    commands.SetVertexBuffer(0, vertices.pos.Slice());
    commands.SetVertexBuffer(1, vertices.attr.Slice());
    commands.SetIndexBuffer(indices.Slice(), Rhi::Format::R32_UInt);
    commands.DrawIndexed(indexCount);
}

void ForwardPipeline::DrawWireSphere(DirectX::XMFLOAT3 position, float radius, DirectX::XMFLOAT3 color)
{
    using namespace DirectX;
    DrawLines(m_wireSphereVB, m_wireSphereIB, m_wireSphereIB.GetCount(),
              XMMatrixScaling(radius, radius, radius) * XMMatrixTranslation(position.x, position.y, position.z), color);
}

void ForwardPipeline::DrawWireBox(DirectX::XMMATRIX world, DirectX::XMFLOAT3 color)
{
    DrawLines(m_wireAABBVB, m_wireAABBIB, m_wireAABBIB.GetCount(), world, color);
}

void ForwardPipeline::DrawWireMesh(const Mesh& mesh, DirectX::XMMATRIX world, DirectX::XMFLOAT3 color)
{
    SetFlat(m_wireOverlayPipelines[m_motion ? 1 : 0], world, color);
    for (uint32_t i = 0; i < mesh.GetSubMeshCount(); ++i)
        if (mesh.GetSubMeshAlphaMode(i) == AlphaMode::Opaque)
            mesh.DrawSubMesh(m_device->Commands(), i, 1, 0, /*positionOnly=*/false);
}

void ForwardPipeline::DrawLine(DirectX::XMFLOAT3 from, DirectX::XMFLOAT3 to, DirectX::XMFLOAT3 color)
{
    SetFlat(m_linePipelines[m_motion ? 1 : 0], DirectX::XMMatrixIdentity(), color);
    const MeshVertexPos vertices[2] = { { from.x, from.y, from.z }, { to.x, to.y, to.z } };
    Rhi::CommandList& commands = m_device->Commands();
    commands.SetVertexBuffer(0, m_device->Upload(vertices, sizeof(vertices), Rhi::Usage::Vertex));
    commands.SetVertexBuffer(1, m_wireAABBVB.attr.Slice());
    commands.Draw(2);
}

} // namespace SE
