#pragma once
#include <DirectXMath.h>
#include <unordered_map>
#include <vector>
#include "Engine/Assets/AssetManager.h"
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RenderQueue.h"
#include "Engine/Renderer/Frustum.h"
#include "Engine/Renderer/OcclusionCuller.h"
#include "Engine/Renderer/Mesh.h"
#include "Engine/Renderer/ToneMap.h"

namespace SE {

class DecalRenderer;

class ForwardPipeline
{
public:
    enum class ViewShading { Lit, Unlit, Wireframe };
    ViewShading viewShading = ViewShading::Lit; // transient viewport override

    // SubMat::slots order (matches MaterialData SlotST / SlotUVA / SlotUVB in Basic.hlsl).
    enum Slot : uint32_t
    {
        SlotAlbedo, SlotNormal, SlotRoughness, SlotEmissive,
        SlotOcclusion, SlotDetailAlbedo, SlotDetailNormal, SlotCount
    };

    // Per-texture UV set and tiling (uv * scale + offset).
    struct SlotTransform
    {
        uint8_t uvSet = 0;
        float   scale[2] = { 1.0f, 1.0f };
        float   offset[2] = { 0.0f, 0.0f };
    };

    // Layered terrain inputs (MaterialKind::Terrain; Basic.hlsl FOX_TERRAIN permutation).
    struct TerrainMat
    {
        AssetHandle<Texture2D> layerAlbedo[k_maxTerrainLayers]; // sRGB; nullptr → default white
        AssetHandle<Texture2D> layerNormal[k_maxTerrainLayers]; // nullptr → flat
        AssetHandle<Texture2D> splat;    // nullptr → default black (layer A only)
        AssetHandle<Texture2D> overlay;  // sRGB; nullptr → no overlay
        float   layerScale[k_maxTerrainLayers] = { 1.0f, 1.0f, 1.0f, 1.0f };
        uint8_t layerUVSet[k_maxTerrainLayers] = { k_worldUVSet, k_worldUVSet, k_worldUVSet, k_worldUVSet };
        uint8_t layerCount = 1;
        bool    albedoAlphaIsRoughness = false;
        uint8_t splatUVSet = 0;
        uint8_t overlayUVSet = 0;
        float   splatUVScale[2] = { 1.0f, 1.0f };
        float   overlayUVScale[2] = { 1.0f, 1.0f };
        float   overlayStrength = 0.0f;
    };

    struct SubMat
    {
        AssetHandle<Texture2D> albedo;
        AssetHandle<Texture2D> normal;
        AssetHandle<Texture2D> roughness;
        AssetHandle<Texture2D> metallic;   // nullptr → default black (0 = dielectric)
        AssetHandle<Texture2D> emissive;   // nullptr → default black (no emission)
        AssetHandle<Texture2D> occlusion;  // nullptr → default white (no occlusion)
        AssetHandle<Texture2D> detailAlbedo; // sRGB; nullptr → not sampled
        AssetHandle<Texture2D> detailNormal; // nullptr → not sampled
        SlotTransform slots[SlotCount];      // metallic follows SlotRoughness
        float     occlusionStrength = 1.0f;
        uint8_t   occlusionChannel = 0;      // 0 = R, 1 = G
        DetailBlend detailAlbedoBlend = DetailBlend::Overlay;
        float     detailAlbedoStrength = 1.0f;
        float     detailAlbedoNeutral = k_defaultDetailAlbedoNeutral;
        float     detailNormalStrength = 1.0f;
        AlphaMode alphaMode  = AlphaMode::Opaque;
        float     alphaCutoff = 0.5f;
        MaterialWorkflow workflow = MaterialWorkflow::SeparateMR; // how to read the roughness map
        float     roughnessScale = 1.0f;   // material roughness factor (scalar workflows)
        float     glossinessFactor = 1.0f; // spec/gloss: multiplier on the roughness map's alpha
        bool      receiveShadows = true;
        DirectX::XMFLOAT3 tint = { 1.0f, 1.0f, 1.0f }; // multiplies the albedo (linear RGB)
        DirectX::XMFLOAT3 emissiveColor = { 1.0f, 1.0f, 1.0f }; // multiplies the emissive map (linear HDR)
        VertexTint vertexTint = VertexTint::None;
        MaterialKind kind = MaterialKind::Standard;
        TerrainMat terrain; // kind == Terrain: replaces albedo/roughness/normal; roughnessScale applies
        AssetHandle<Texture2D> clearcoatTex;          // nullptr → not sampled
        AssetHandle<Texture2D> clearcoatRoughnessTex; // nullptr → not sampled
        SlotTransform clearcoatSlot;
        SlotTransform clearcoatRoughnessSlot;
        float     clearcoat = 0.0f;
        float     clearcoatRoughness = 0.0f;
        bool      clearcoatMaskFromAlbedoAlpha = false;
        bool      billboard = false; // cylindrical billboard: VS turns the card about +Y to the camera
        // Mesh decal (SubMeshInfo::decal): blended after opaque geometry with a depth
        // bias, ordered by decalOrder; never receives projected decals.
        bool      decal = false;
        int8_t    decalOrder = 0;
        // Emissive multiplier (0 switches a lamp off) and how physically the emission
        // follows exposure (ToneMap::SelfLitScale weight).
        float     emissiveIntensity = 1.0f;
        float     emissiveExposureWeight = ToneMap::k_defaultEmissiveExposureWeight;
        bool      cabin = false; // reflects the sky only through the windows (CabinOcclusion)
        bool      water = false; // drifting waves (SubMeshInfo::water)
    };

    bool Init(Rhi::Device& device, AssetManager& assets);

    // Targets of a lit pass: the scene colour (RGBA16F) and D32 depth, with `motion` also
    // the normal (RGBA16F) and velocity (RG16F) targets.
    static void SetTargets(Rhi::GraphicsPipelineDesc& desc, bool motion);

    // How a view is drawn: in one pass, or as a prepass (depth, normal, roughness and velocity of
    // opaque and cutout surfaces) and a lit pass that shades only what is visible.
    enum class Stage : uint8_t { Full, Prepass, Lit };

    // What the lit pass darkens ambient light and sunlight with, made from the prepass; null = nothing.
    void SetScreenOcclusion(const Rhi::TexturePtr& ambientVisibility, const Rhi::TexturePtr& contactShadow)
    {
        m_ambientVisibility = ambientVisibility;
        m_contactShadow     = contactShadow;
    }

    // Ray-traced reflections (RayReflections). The limit goes in before the prepass, 0 = off; the textures before
    // the lit pass.
    void SetRayReflectionLimit(float maxRoughness) { m_rayReflectionLimit = maxRoughness; }
    void SetRayReflections(const Rhi::TexturePtr& radiance, const Rhi::TexturePtr& viewZ, float exposure)
    {
        m_rayReflections = radiance;
        m_rayReflectionZ = viewZ;
        m_rayReflectionExposure = exposure;
    }

    // Starts drawing into the current render pass; the draws below stay inside it. `lighting`
    // holds the b, t and s slots of lights, shadows, environment and probes. clipPlaneY: draw
    // only what is above this height and both sides of it (planar reflection view).
    void Begin(Rhi::Device& device, DirectX::XMMATRIX view, DirectX::XMMATRIX proj,
               const Rhi::Bindings& lighting, bool motion, const float* clipPlaneY = nullptr, Stage stage = Stage::Full);

    // Projected decals of this frame (t30-t32), used by every Begin(); null or an
    // empty renderer disables them. Draws submitted with receiveDecals shade the
    // decals whose bounds touch theirs.
    void SetDecals(const DecalRenderer* decals) { m_decals = decals; }

    // Matrices for motion vector output (TAA). Call after Begin(). Both must be
    // jitter-free; without this call velocity resolves to zero.
    void SetTemporalMatrices(DirectX::XMMATRIX prevViewProj,
                             DirectX::XMMATRIX viewProjNoJitter);

    // The reflection a horizontal plane shows instead of the environment.
    struct PlanarReflection
    {
        Rhi::TextureView  image;
        DirectX::XMMATRIX viewProj;
        float             planeY;
        float             strength;
    };

    // Staggered cutout coverage (b4): alpha-tested pixels blend the threshold
    // with interleaved gradient noise by up to width, animated by frameIndex.
    // Use a non-zero width only while a temporal resolve (TAA or FSR) is active.
    void SetCutoutDither(uint32_t frameIndex, float width);

    // Seconds that move the waves of water materials (b4).
    void SetTime(float seconds) { m_time = seconds; }

    // Per-frame radiance scales (b4): the lit output is multiplied by preExposure
    // (ToneMap::BeginFrame); envDecode undoes the storage scale of the global IBL
    // maps (EnvironmentLighting::GetStorageScale). Planar reflections rendered this
    // frame are already pre-exposed. Applies from the next Begin().
    void SetRadianceScales(float preExposure, float envDecode);

    // Global overrides applied on top of per-submesh material values during Flush().
    // tint replaces AlbedoTint, roughnessScale/metallic multiply texture values,
    // debugShadow enables the shadow-factor debug view.
    void SetGlobalMaterialParams(DirectX::XMFLOAT3 tint, float roughnessScale,
                                 float metallic, float debugShadow);

    // --- Queued rendering (M42) ---
    // Submit a mesh for sorted draw. Call Flush() after all submits to actually draw.
    // prevModel: last frame's model matrix for per-object motion vectors;
    // nullptr means the object did not move (velocity from camera only).
    // Culls the whole mesh, then each submesh, then each placement of an instanced
    // submesh against the view frustum and the occlusion culler, if set; each
    // submesh sorts by the view depth of its own bounds centre. receiveDecals:
    // opaque and cutout submeshes take the projected decals (SetDecals) that touch
    // their bounds; off for moving objects (vehicles), which would slide under them.
    void SubmitMesh(const Mesh& mesh, DirectX::XMMATRIX model,
                    const std::vector<SubMat>& mats, bool transparent = false,
                    const DirectX::XMMATRIX* prevModel = nullptr, bool receiveDecals = true);
    // Opaque and cutout submeshes submitted at least k_minInstanceGroup times with
    // identical materials are drawn first as one instanced draw each;
    // the rest follow in sorted order. Leaves the queue empty.
    void Flush();
    // In the lit pass: draws what the prepass's Flush collected, blended surfaces included. No
    // other view may use this pipeline in between.
    void DrawQueued();

    // Also skip what `culler` reports hidden, until the next Begin(). Main view only:
    // its depth is the main camera's.
    void SetOcclusionCuller(const OcclusionCuller* culler) { m_occlusion = culler; }

    // --- Immediate rendering ---
    void DrawSphere(DirectX::XMFLOAT3 position, float radius, DirectX::XMFLOAT3 tint,
                    const DirectX::XMMATRIX* prevModel = nullptr);

    // Debug wire draws — unlit flat color, LINELIST topology.
    void DrawWireSphere(DirectX::XMFLOAT3 position, float radius, DirectX::XMFLOAT3 color);
    void DrawWireBox(DirectX::XMMATRIX world, DirectX::XMFLOAT3 color);
    void DrawLine(DirectX::XMFLOAT3 from, DirectX::XMFLOAT3 to, DirectX::XMFLOAT3 color);
    // Line list in one draw: points holds pairs of world-space endpoints.
    void DrawLines(const std::vector<DirectX::XMFLOAT3>& points, DirectX::XMFLOAT3 color);
    // Triangle edges of the mesh's opaque submeshes (what a static mesh
    // collider is built from), drawn over the shaded surface.
    void DrawWireMesh(const Mesh& mesh,
                      DirectX::XMMATRIX world, DirectX::XMFLOAT3 color);

    // Draw a sphere with explicit PBR textures and a metallic override scalar.
    // Uses the SubMat's albedo/normal/roughness textures.
    void DrawPBRSphere(DirectX::XMFLOAT3 position, float radius,
                       const SubMat& mat, float metallic, float roughnessScale = 1.0f,
                       DirectX::XMFLOAT3 tint = { 1.f, 1.f, 1.f },
                       float emissiveIntensity = 1.0f,
                       DirectX::XMFLOAT3 emissiveColor = { 1.f, 1.f, 1.f },
                       const DirectX::XMMATRIX* prevModel = nullptr);

    // Draw a horizontal unit plane scaled to the given half-extents, with PBR textures.
    void DrawPBRPlane(DirectX::XMFLOAT3 center, float halfSizeX, float halfSizeZ,
                      const SubMat& mat, float metallic, float roughnessScale = 1.0f,
                      DirectX::XMFLOAT3 tint = { 1.f, 1.f, 1.f },
                      float emissiveIntensity = 1.0f,
                      DirectX::XMFLOAT3 emissiveColor = { 1.f, 1.f, 1.f },
                      const DirectX::XMMATRIX* prevModel = nullptr,
                      const PlanarReflection* reflection = nullptr);

    // Submesh draws since the last Begin(), one per instanced group; several go out in one indirect call.
    uint32_t GetLastDrawCalls() const { return m_lastDrawCalls; }
    uint32_t GetLastCulledCount() const { return m_lastCulled; }
    // Submeshes inside the frustum but hidden behind others (not in the culled count).
    uint32_t GetLastOccludedCount() const { return m_lastOccluded; }
    // Instanced draws issued since the last Begin() and the submeshes they covered.
    uint32_t GetLastInstancedDraws() const { return m_lastInstancedDraws; }
    uint32_t GetLastInstancedItems() const { return m_lastInstancedItems; }

    static constexpr uint32_t k_minInstanceGroup = 2;

    static constexpr uint32_t k_materialTextureCount = 20;
    // Field-for-field mirror of Basic.hlsl MaterialData, an element of t33. Defaults are the neutral
    // material: identity slot transforms on UV0, no occlusion or detail maps.
    struct MaterialData
    {
        DirectX::XMFLOAT3 albedoTint; float roughnessScale;
        float metallic; float unlit; float debugShadow; float alphaCutoff;
        float emissiveIntensity; DirectX::XMFLOAT3 emissiveColor;
        float workflow; float glossinessFactor; float receiveShadows; float occlusionStrength = 1.0f;
        DirectX::XMFLOAT4 slotST[SlotCount] = { // xy scale, zw offset
            { 1, 1, 0, 0 }, { 1, 1, 0, 0 }, { 1, 1, 0, 0 }, { 1, 1, 0, 0 },
            { 1, 1, 0, 0 }, { 1, 1, 0, 0 }, { 1, 1, 0, 0 } };
        DirectX::XMFLOAT4 slotUVA;   // UV set of slots 0-3
        DirectX::XMFLOAT4 slotUVB;   // UV set of slots 4-6, w = detail normal strength
        DirectX::XMFLOAT4 slotFlags; // x hasOcclusion, y hasDetailAlbedo, z hasDetailNormal, w occlusionChannel
        DirectX::XMFLOAT4 tintParams = { 0.0f, 0.0f, 1.0f, 4.59479f }; // x = VertexTint (0..2), y = DetailBlend (0..2), z = detailAlbedoStrength, w = 1 / detailAlbedoNeutral
        DirectX::XMFLOAT4 terrainScale = { 1.0f, 1.0f, 1.0f, 1.0f }; // uv scale of layers A-D
        DirectX::XMFLOAT4 terrainParams;  // x layerCount, y albedoAlphaIsRoughness, z overlayStrength, w overlay uvSet
        DirectX::XMFLOAT4 terrainParams2; // x splat uvSet, y uv sets of layers A-D, 2 bits each
        DirectX::XMFLOAT4 terrainST = { 1.0f, 1.0f, 1.0f, 1.0f }; // xy splat uv scale, zw overlay uv scale
        DirectX::XMFLOAT4 clearcoat = { 0.0f, 0.0f, 0.0f, 0.0f }; // x factor, y roughness, z maskFromAlbedoAlpha, w hasTextures (1 coat, 2 rough)
        DirectX::XMFLOAT4 clearcoatST[2] = { { 1, 1, 0, 0 }, { 1, 1, 0, 0 } }; // 0 coat, 1 coat roughness: xy scale, zw offset
        DirectX::XMFLOAT4 clearcoatUV = { 0.0f, 0.0f, 0.0f, 0.0f }; // x coat uv set, y coat-roughness uv set
        DirectX::XMFLOAT4 extraParams = { 0.0f, 0.0f, 0.0f, 0.0f }; // x = 1 cylindrical billboard (VS), y emissive exposure weight, z = 1 cabin, w = 1 water
        uint32_t textures[k_materialTextureCount] = {}; // Device::TextureIndex in k_materialTextures order; 0 reads as zero
    };
    static_assert(sizeof(MaterialData) == 464, "MaterialData must match Basic.hlsl");
    // Projected decals (SetDecals) whose bounds touch worldBounds, as DecalMask bits.
    uint64_t DecalMaskFor(const AABB& worldBounds) const;
    // What Basic.hlsl reads per pass: `lighting` (see Begin) and the frame's own constants, samplers and decals.
    Rhi::Bindings PassBindings(Rhi::Device& device, const Rhi::Bindings& lighting, const float* clipPlaneY = nullptr) const;
    MaterialData BuildMaterial(const SubMat& mat) const;
    // The built-in shapes: scalars for everything a SubMat would add but its five basic textures.
    MaterialData ShapeMaterial(const SubMat& mat, DirectX::XMFLOAT3 tint, float roughnessScale, float metallic,
                               float emissiveIntensity = 1.0f, DirectX::XMFLOAT3 emissiveColor = { 1.f, 1.f, 1.f }) const;
    const Rhi::Geometry& Sphere() const { return *m_sphere; } // radius 1
    const Rhi::Geometry& Plane() const { return *m_plane; }   // 2 x 2, facing +Y

private:
    struct ForwardShadowCBData
    {
        float frameIndex;        // dither animation step for cutout coverage
        float cutoutDitherWidth; // 0 disables the dithered cutout threshold
        float preExposure;       // lit output multiplier (ToneMap pre-exposure)
        float envDecode;         // 1 / global IBL storage scale
        float selfLitRefExposure; // ToneMap::SelfLitRefExposure
        float rayReflectionLimit;
        float rayReflectionExposure; // RayReflections::Exposure
        float time;                  // s, moves water
    };

    struct ViewCBData
    {
        DirectX::XMFLOAT4X4 view;
        DirectX::XMFLOAT4X4 projection;
        DirectX::XMFLOAT4X4 viewProjNoJitter;  // current frame, no TAA jitter
        DirectX::XMFLOAT4X4 prevViewProj;      // last frame, no TAA jitter
    };
    // One drawn object, an element of t29 (Basic.hlsl InstanceData).
    struct InstanceData
    {
        DirectX::XMFLOAT4X4 model;
        DirectX::XMFLOAT4X4 prevModel;         // last frame's model matrix
        uint32_t decalMask[2]; // projected decals to shade (bit i = DecalRenderer decal i)
        uint32_t materialIndex; // into the material table (t33)
        uint32_t pad;
    };
    struct PlanarReflectionCBData
    {
        DirectX::XMFLOAT4X4 reflectionViewProj;
        float planeY;
        float planarStrength;
        float planarEnabled;
        float clipEnabled;
    };

    // Blend, depth and raster state of a draw: the alpha mode, or a mesh decal.
    enum class DrawState : uint8_t { Opaque, Cutout, Transparent, Decal };
    static DrawState StateOf(AlphaMode mode, bool decal)
    {
        return decal ? DrawState::Decal : static_cast<DrawState>(mode);
    }

    // Stored per-submit for Flush() to reference.
    struct QueuedDraw
    {
        const Mesh*              mesh;
        const std::vector<SubMat>* mats;
    };

    // Flush() scratch: an opaque/cutout queue item.
    struct InstanceCandidate
    {
        const Mesh*   mesh;
        const SubMat* mat;
        uint32_t      subMesh;
        uint32_t      item;     // index into the sorted queue
        uint32_t      material; // index into m_materials
    };
    // One draw call: `count` instances of a submesh with the same material.
    struct DrawItem
    {
        const Mesh*  mesh;
        uint32_t     subMesh;
        uint32_t     firstInstance; // into m_instanceData
        uint32_t     count;
        DrawState    state;
        MaterialKind kind;
        float        depth;         // nearest member's sort depth
    };

    // The material's place in m_materials; built once per Flush.
    uint32_t MaterialIndexOf(const SubMat& mat);
    static InstanceData MakeInstance(DirectX::FXMMATRIX model, DirectX::CXMMATRIX prevModel, uint64_t decalMask,
                                     uint32_t material);
    // View constants and the tables the following draws read.
    Rhi::Bindings DrawBindings(const InstanceData* instances, size_t instanceCount, const MaterialData* materials,
                               size_t materialCount);
    void SetPipeline(const Rhi::PipelinePtr& pipeline);
    void SetPipeline(DrawState state, MaterialKind kind);
    // Groups the sorted queue's repeated opaque/cutout submeshes into one draw each, in m_draws;
    // marks their items in m_instanced.
    void GroupInstances();

    void DrawShape(const Rhi::Geometry& shape, const MaterialData& material, DirectX::FXMMATRIX model,
                   const DirectX::XMMATRIX* prevModel, uint64_t decalMask,
                   const PlanarReflection* reflection = nullptr);
    // Flat, unlit colour with `pipeline`.
    void SetFlat(const Rhi::PipelinePtr& pipeline, const InstanceData* instances, size_t count, DirectX::XMFLOAT3 color);
    void DrawLineShape(const Rhi::Geometry& shape, DirectX::FXMMATRIX world, DirectX::XMFLOAT3 color);

    // Basic.hlsl by [motion targets][material kind][draw state][wireframe].
    Rhi::PipelinePtr m_pipelines[2][2][4][2];
    Rhi::PipelinePtr m_prepassPipelines[2][2]; // [material kind][opaque, cutout]
    Rhi::PipelinePtr m_litPipelines[2][4];     // [material kind][draw state] after a prepass
    Rhi::PipelinePtr m_linePipelines[2];        // [motion targets]
    Rhi::PipelinePtr m_wireOverlayPipelines[2]; // triangle edges over the surface they lie on
    Rhi::SamplerPtr  m_sampler;
    Rhi::SamplerPtr  m_decalSampler; // s3: anisotropic clamp for the decal arrays
    Rhi::SamplerPtr  m_envSampler;   // s4: equirect maps, U wraps and V clamps
    Rhi::SamplerPtr  m_clampSampler; // s5: BRDF LUT and planar reflection

    // Set by Begin.
    Rhi::Device*     m_device = nullptr;
    bool             m_motion = false;
    Stage            m_stage = Stage::Full;
    Rhi::TexturePtr  m_ambientVisibility;
    Rhi::TexturePtr  m_rayReflections, m_rayReflectionZ;
    float            m_rayReflectionLimit = 0.0f;
    float            m_rayReflectionExposure = 1.0f;
    Rhi::TexturePtr  m_contactShadow;
    bool             m_twoSided = false; // reflected views turn the winding around
    Rhi::PipelinePtr m_boundPipeline;

    DirectX::XMFLOAT3 m_globalTint = { 1.0f, 1.0f, 1.0f };
    float m_globalRoughnessScale = 1.0f;
    float m_globalMetallic = 1.0f;
    float m_globalDebugShadow = 0.0f;
    uint32_t                                  m_cutoutFrameIndex  = 0;
    float                                     m_cutoutDitherWidth = 0.0f;
    float                                     m_time = 0.0f;
    float                                     m_preExposure = 1.0f;
    float                                     m_envDecode = 1.0f;
    Rhi::GeometryPtr m_sphere;
    Rhi::GeometryPtr m_wireSphere;
    Rhi::GeometryPtr m_wireBox;
    Rhi::GeometryPtr m_plane;

    AssetHandle<Texture2D> m_defaultWhite;
    AssetHandle<Texture2D> m_defaultBlack;
    AssetHandle<Texture2D> m_defaultNormal;

    const DecalRenderer*   m_decals = nullptr;

    DirectX::XMMATRIX m_view = {};
    DirectX::XMMATRIX m_proj = {};
    DirectX::XMMATRIX m_viewProjNoJitter = DirectX::XMMatrixIdentity();
    DirectX::XMMATRIX m_prevViewProj = DirectX::XMMatrixIdentity();
    Frustum                  m_frustum;

    RenderQueue              m_queue;
    std::vector<QueuedDraw>  m_queuedDraws;
    uint32_t                 m_lastDrawCalls = 0;
    uint32_t                 m_lastCulled    = 0;
    uint32_t                 m_lastOccluded  = 0;
    const OcclusionCuller*   m_occlusion     = nullptr;
    uint32_t                 m_lastInstancedDraws = 0;
    uint32_t                 m_lastInstancedItems = 0;

    // Flush scratch, reused across frames.
    std::vector<InstanceCandidate>  m_candidates;
    std::vector<MaterialData>       m_materials;
    std::unordered_map<const SubMat*, uint32_t> m_materialOf;
    std::vector<DrawItem>           m_draws;
    std::vector<InstanceData>       m_instanceData; // SubmitMesh's placements, then Flush's groups
    std::vector<uint8_t>            m_clusterView;  // SubmitMesh scratch, per instance cluster
    std::vector<MeshVertexPos>      m_linePositions; // DrawLines scratch
    std::vector<MeshVertexAttrs>    m_lineAttrs;
    std::vector<Rhi::DrawArguments> m_arguments; // of m_draws
    // The last Flush on the GPU; valid until the end of the frame.
    Rhi::Bindings                   m_drawBindings;
    Rhi::BufferSlice                m_drawArguments;
    std::vector<uint8_t>            m_instanced; // per sorted queue item
};

} // namespace SE
