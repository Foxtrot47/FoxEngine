#pragma once
#include "Engine/RHI/Rhi.h"
#include <DirectXMath.h>
#include <vector>
#include <string>
#include <cstdint>
#include <functional>
#include <utility>
#include "Engine/RHI/GeometryPool.h"
#include "Engine/Physics/AABB.h"

namespace SE {

// Vertex layout used for all mesh geometry.
// Matches the vertex attributes in ForwardPipeline.cpp and Basic.hlsl VSIn.
struct MeshVertex
{
    float x = 0.0f,  y = 0.0f,  z = 0.0f;    // POSITION
    float nx = 0.0f, ny = 0.0f, nz = 0.0f;   // NORMAL
    float u = 0.0f,  v = 0.0f;               // TEXCOORD0
    float tx = 0.0f, ty = 0.0f, tz = 0.0f;   // TANGENT
    float bx = 0.0f, by = 0.0f, bz = 0.0f;   // BINORMAL (bitangent)
    float u1 = 0.0f, v1 = 0.0f;              // TEXCOORD1
    float u2 = 0.0f, v2 = 0.0f;              // TEXCOORD2
    uint32_t color = 0xFFFFFFFFu;            // COLOR0 (RGBA8 UNORM, R in low byte)
};

// GPU split streams built from MeshVertex at upload time:
//   Stream 0 (12 B): position only — opaque shadow passes fetch only this (~6.3x less BW).
//   Stream 1 (64 B): shading attributes (normals, UVs, tangents, colour) for lit & cutout passes.
struct MeshVertexPos
{
    float x = 0.0f, y = 0.0f, z = 0.0f;
};
struct MeshVertexAttrs
{
    float nx = 0.0f, ny = 0.0f, nz = 0.0f;
    float u = 0.0f,  v = 0.0f;
    float tx = 0.0f, ty = 0.0f, tz = 0.0f;
    float bx = 0.0f, by = 0.0f, bz = 0.0f;
    float u1 = 0.0f, v1 = 0.0f;
    float u2 = 0.0f, v2 = 0.0f;
    uint32_t color = 0xFFFFFFFFu;
};
static_assert(sizeof(MeshVertexPos) == Rhi::GeometryPool::k_positionStride && sizeof(MeshVertexAttrs) == Rhi::GeometryPool::k_attributeStride,
              "the split streams match the geometry pool");

// Splits the vertices into the two streams and puts them in the device's geometry pool.
Rhi::GeometryPtr CreateGeometry(Rhi::Device& device, const MeshVertex* vertices, size_t vertexCount,
                                const uint32_t* indices, size_t indexCount);

// Per-submesh material as extracted from the source file.
enum class AlphaMode : uint8_t { Opaque, Cutout, Transparent };

// How the roughness-slot texture (t1) is interpreted:
//  SeparateMR:    t1.r = roughness, metallic map (t7.r) is separate
//  PackedMR:      t1 = (unused, roughness, metallic) — glTF metallic-roughness or ORCA FBX
//  SpecularGloss: t1.rgb = specular color (F0), t1.a = glossiness
enum class MaterialWorkflow : uint8_t { SeparateMR, PackedMR, SpecularGloss };
// How vertex colour (COLOR0) tints albedo in Basic.hlsl.
enum class VertexTint : uint8_t { None, Multiply, AlbedoAlphaMask, MultiplyAlpha };
// How detail albedo (t14) blends with base albedo in Basic.hlsl.
enum class DetailBlend : uint8_t { Overlay, Multiply, AlphaBlend };
// Standard: the texture slots below. Terrain: SubMeshInfo::terrain replaces albedo,
// roughness and normal sampling (Basic.hlsl FOX_TERRAIN permutation).
enum class MaterialKind : uint8_t { Standard, Terrain };

// One material texture: path relative to GetDirectory() (empty = no texture), the UV
// set it samples (0..2 = TEXCOORD_0..2, 3 = world X/Z) and its tiling, applied as uv * scale + offset.
struct TextureSlot
{
    std::string path;
    uint8_t uvSet = 0;
    float scale[2] = { 1, 1 };
    float offset[2] = { 0, 0 };
};

constexpr uint32_t k_maxTerrainLayers = 4;
// Linear neutral value of an sRGB 0.5 mid-grey detail overlay texture (1 / 4.59479).
constexpr float k_defaultDetailAlbedoNeutral = 0.2176376f;

constexpr uint8_t k_worldUVSet = 3; // TextureSlot::uvSet value for world X/Z

// Layered terrain from a .foxmat sidecar (glTF extras.fox.material). Layer i samples
// layerUVSet[i] * layerScale[i]; layers B..D lerp over A by splat R, G, B; the overlay
// multiplies the result (w = overlayStrength * overlay.a). Paths are relative to the
// mesh directory like TextureSlot::path; only splat and overlay use uvSet and scale.
struct TerrainMaterial
{
    TextureSlot layerAlbedo[k_maxTerrainLayers];
    TextureSlot layerNormal[k_maxTerrainLayers]; // empty = flat
    float       layerScale[k_maxTerrainLayers] = { 1, 1, 1, 1 };
    uint8_t     layerUVSet[k_maxTerrainLayers] = { k_worldUVSet, k_worldUVSet, k_worldUVSet, k_worldUVSet };
    uint8_t     layerCount = 0;
    bool        albedoAlphaIsRoughness = false;
    TextureSlot splat, overlay;
    float       overlayStrength = 0.0f;
    float       roughnessScale = 1.0f;
};

struct SubMeshInfo
{
    TextureSlot albedo, normal, roughness, emissive, occlusion, detailAlbedo, detailNormal;
    float       occlusionStrength = 1.0f;    // ao = lerp(1, occlusion, strength)
    uint8_t     occlusionChannel = 0;        // 0 = R, 1 = G
    DetailBlend detailAlbedoBlend = DetailBlend::Overlay;
    float       detailAlbedoStrength = 1.0f;
    float       detailAlbedoNeutral = k_defaultDetailAlbedoNeutral;
    float       detailNormalStrength = 1.0f;
    AlphaMode   alphaMode = AlphaMode::Opaque;
    float       alphaCutoff = 0.5f;
    MaterialWorkflow workflow = MaterialWorkflow::SeparateMR;
    float       roughnessFactor = 1.0f;   // scalar roughness for texture-less MR materials
    float       glossinessFactor = 1.0f;  // scalar glossiness for spec/gloss materials
    VertexTint  vertexTint = VertexTint::None;
    MaterialKind kind = MaterialKind::Standard;
    TerrainMaterial terrain;                 // used when kind == Terrain
    float       clearcoat = 0.0f;
    float       clearcoatRoughness = 0.0f;
    TextureSlot clearcoatTex, clearcoatRoughnessTex;
    bool        clearcoatMaskFromAlbedoAlpha = false;
    // Cylindrical billboard (glTF extras.fox.billboard): vertices sit at the card's base
    // point, (u2, v2) hold the (side, up) offset in metres and UV set 2 is unavailable.
    bool        billboard = false;
    // Mesh decal (glTF extras.fox.decal): geometry lying on another surface, alpha-blended
    // over it after the opaque pass with a depth bias; alphaMode is Transparent.
    // decalOrder sorts overlapping decals (higher draws later, on top).
    bool        decal = false;
    int8_t      decalOrder = 0;
    // Open water (glTF extras.fox.water): the normal map drifts over world X/Z as waves
    // (Basic.hlsl SampleWater); the slot's UVs are not used.
    bool        water = false;
    // Ground surface name for wheel contact (glTF extras.fox.surface; level surface
    // table entry). Empty: the collider body's surface.
    std::string surface;
};

// Calls fn(const std::string&) for every non-empty texture path of the material.
template <typename Fn>
void ForEachTexturePath(const SubMeshInfo& info, Fn&& fn)
{
    for (const TextureSlot* slot : { &info.albedo, &info.normal, &info.roughness, &info.emissive,
                                     &info.occlusion, &info.detailAlbedo, &info.detailNormal,
                                     &info.clearcoatTex, &info.clearcoatRoughnessTex,
                                     &info.terrain.splat, &info.terrain.overlay })
        if (!slot->path.empty())
            fn(slot->path);
    for (uint32_t i = 0; i < k_maxTerrainLayers; ++i)
        for (const TextureSlot* slot : { &info.terrain.layerAlbedo[i], &info.terrain.layerNormal[i] })
            if (!slot->path.empty())
                fn(slot->path);
}

// One placement of an instanced submesh.
struct MeshInstance
{
    DirectX::XMFLOAT4X4 transform; // submesh vertices -> mesh space; never mirrors
    AABB                bounds;    // mesh space
};

// Placements of one submesh that lie in the same cluster (Mesh::GetInstanceClusters).
struct MeshInstanceRun
{
    uint32_t cluster, first, count;
};

struct MeshSubMeshSource
{
    uint32_t firstVertex = 0;   // into MeshSourceData::vertices
    uint32_t vertexCount = 0;
    uint32_t firstIndex  = 0;   // into MeshSourceData::indices; index values are submesh-local
    uint32_t indexCount  = 0;
    // Into MeshSourceData::instances. Zero: drawn once, vertices in mesh space.
    uint32_t firstInstance = 0;
    uint32_t instanceCount = 0;
    SubMeshInfo material;
    AABB bounds; // mesh space, this submesh only (every instance)
};

struct MeshSourceData
{
    std::vector<MeshVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<MeshSubMeshSource> subMeshes;
    std::vector<MeshInstance> instances;
    std::vector<std::string> sourceFiles; // every file the importer read (normalized, sorted, unique); cache invalidation inputs
    std::string directory;
    AABB bounds;
};

// Source importer for Mesh::Import. Auto selects Gltf for .gltf/.glb and Assimp otherwise.
enum class MeshImporter : uint8_t { Auto, Assimp, Gltf };

// How rays see a submesh: not at all, as a solid, or through an alpha test.
enum class RayVisibility : uint8_t { None, Opaque, Cutout };

// A mesh for ray tracing: the submeshes drawn once share a group, each instanced one has its own.
struct RayMesh
{
    struct Part
    {
        uint32_t subMesh;
        uint32_t triangles;  // of the submesh; billboards have as many again for their second card
        uint64_t positions, attributes, indices; // Device::Address
    };
    // Geometry i of `structure` is parts[i].
    struct Group
    {
        Rhi::AccelerationStructurePtr structure;
        std::vector<Part>             parts;
    };
    std::vector<Group> groups; // those with something to hit
};

class Mesh
{
public:
    // Called periodically during import with normalized progress. Return false to cancel.
    using ImportProgressCallback = std::function<bool(float)>;

    // Bump `k_meshCacheVersion` (`MeshCache.cpp`) whenever this code changes import
    // output; Assimp upgrades are detected by the cache itself, cgltf upgrades by its
    // pinned version in `ImporterVersion` (`MeshCache.cpp`), which must follow vcpkg.
    static bool Import(const char* path, MeshSourceData& output,
                       const ImportProgressCallback& progress = {},
                       std::string* error = nullptr,
                       MeshImporter importer = MeshImporter::Auto);
    // The importer `Import` uses for `path` (never Auto).
    static MeshImporter ResolveImporter(const std::string& path, MeshImporter importer = MeshImporter::Auto);
    // Directory part of `path` including the trailing separator, or "" if none.
    static std::string SourceDirectory(const std::string& path);
    // `dynamicVertices`: the vertices can be rewritten with UpdateVertices.
    bool Upload(Rhi::Device& device, MeshSourceData&& source, bool dynamicVertices = false);
    // Replaces a submesh's vertices (as many as were uploaded) and bounds; outside render passes.
    void UpdateVertices(Rhi::Device& device, uint32_t index, const MeshVertexPos* positions,
                        const MeshVertexAttrs* attrs, uint32_t vertexCount, const AABB& bounds);
    bool CreateDynamicQuadMesh(Rhi::Device& device, uint32_t maxQuads, const SubMeshInfo& info);
    // Replaces vertexCount vertices from firstVertex on; positions and attrs point at the first new one.
    void UpdateDynamicVertices(Rhi::Device& device, uint32_t firstVertex, const MeshVertexPos* positions,
                               const MeshVertexAttrs* attrs, uint32_t vertexCount);
    void SetDynamicRange(uint32_t activeIndexCount, const AABB& bounds);
    // Streams 0 and 1, or only the 12-byte positions of stream 0 (opaque shadows).
    void DrawSubMesh(Rhi::CommandList& commands, uint32_t index, uint32_t instanceCount, uint32_t firstInstance,
                     bool positionOnly) const;
    // For drawing many submeshes at once: those in the same chunk share its buffers.
    const Rhi::GeometryChunk* GetChunk(uint32_t index) const { return m_subMeshes[index].geometry->Chunk(); }
    Rhi::DrawArguments GetDrawArguments(uint32_t index, uint32_t instanceCount, uint32_t firstInstance) const
    {
        return m_subMeshes[index].geometry->Arguments(m_subMeshes[index].drawIndexCount, instanceCount, firstInstance);
    }

    // With one entry per submesh; built on first use, for each combination asked for.
    const RayMesh& GetRayMesh(Rhi::Device& device, const std::vector<RayVisibility>& visibility) const;

    uint32_t         GetSubMeshCount() const { return static_cast<uint32_t>(m_subMeshes.size()); }
    const SubMeshInfo& GetSubMeshInfo(uint32_t index) const { return m_subMeshes[index].info; }
    AlphaMode        GetSubMeshAlphaMode(uint32_t index) const { return m_subMeshes[index].info.alphaMode; }
    const AABB&      GetSubMeshBounds(uint32_t index) const { return m_subMeshes[index].bounds; }
    // Placements of the submesh; empty when it is drawn once, in mesh space.
    const std::vector<MeshInstance>& GetSubMeshInstances(uint32_t index) const { return m_subMeshes[index].instances; }
    // Bounds of small groups of nearby placements, whatever their submesh: tested once per
    // view, they reject most placements without looking at them.
    const std::vector<AABB>& GetInstanceClusters() const { return m_instanceClusters; }
    // Every placement of the submesh, by cluster.
    const std::vector<MeshInstanceRun>& GetSubMeshInstanceRuns(uint32_t index) const { return m_subMeshes[index].runs; }
    const std::string& GetDirectory() const { return m_directory; }
    const AABB&      GetBounds() const { return m_bounds; }

private:
    struct SubMesh
    {
        Rhi::GeometryPtr geometry;
        uint32_t    drawIndexCount = 0; // <= the geometry's; allows partial draw of dynamic meshes
        SubMeshInfo info;
        AABB        bounds;
        // What rays are traced against when it is not the geometry itself, with the vertices and
        // triangles in its order. Billboards, whose vertices have no extent of their own: two cards
        // at right angles, which unlike the drawn cards follow the scale and tilt of their object.
        // Dynamic vertices: the latest, since structures are built before the frame's copies.
        std::vector<MeshVertexPos> rayPositions;
        std::vector<uint32_t>      rayIndices;
        std::vector<MeshInstance>    instances; // in cluster order
        std::vector<MeshInstanceRun> runs;
    };

    void UploadInstances(const MeshSourceData& source);

    std::vector<SubMesh> m_subMeshes;
    std::vector<AABB>    m_instanceClusters;
    mutable std::vector<std::pair<std::vector<RayVisibility>, RayMesh>> m_rayMeshes;
    std::string          m_directory;
    AABB                 m_bounds;
};

} // namespace SE
