#include "Engine/Renderer/Mesh.h"
#include "Engine/Core/Logger.h"
#include "Renderer/GltfImport.h"
#include <assimp/Importer.hpp>
#include <assimp/DefaultIOSystem.h>
#include <assimp/IOSystem.hpp>
#include <assimp/scene.h>
#include <assimp/postprocess.h>
#include <assimp/material.h>
#include <assimp/GltfMaterial.h>
#include <assimp/ProgressHandler.hpp>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <numeric>
#include <utility>
#include <vector>

namespace SE {

namespace {

class ResponsiveProgressHandler final : public Assimp::ProgressHandler
{
public:
    explicit ResponsiveProgressHandler(Mesh::ImportProgressCallback callback)
        : m_callback(std::move(callback)) {}

    bool Update(float percentage) override
    {
        return !m_callback || m_callback(percentage * 0.8f);
    }

private:
    Mesh::ImportProgressCallback m_callback;
};

// Records every file the importer opens for reading (side files such as .bin
// buffers and .mtl libraries) so cooked entries can be invalidated on change.
// DefaultIOSystem is final, hence composition.
class DependencyTrackingIOSystem final : public Assimp::IOSystem
{
public:
    explicit DependencyTrackingIOSystem(std::vector<std::string>& files) : m_files(files) {}

    bool Exists(const char* file) const override { return m_inner.Exists(file); }
    char getOsSeparator() const override { return m_inner.getOsSeparator(); }
    void Close(Assimp::IOStream* file) override { m_inner.Close(file); }
    bool ComparePaths(const char* one, const char* second) const override
    {
        return m_inner.ComparePaths(one, second);
    }

    Assimp::IOStream* Open(const char* file, const char* mode) override
    {
        Assimp::IOStream* stream = m_inner.Open(file, mode);
        if (stream && mode && mode[0] == 'r')
            m_files.push_back(std::filesystem::path(file).lexically_normal().generic_string());
        return stream;
    }

private:
    Assimp::DefaultIOSystem m_inner;
    std::vector<std::string>& m_files;
};

} // anonymous namespace

static std::string GetTexturePath(const aiMaterial* mat, aiTextureType type)
{
    aiString s;
    if (mat->GetTexture(type, 0, &s) == AI_SUCCESS && s.length > 0 && s.C_Str()[0] != '*')
        return s.C_Str();
    return {};
}

// Texture path plus the UV channel it samples (clamped to the three engine UV sets).
static TextureSlot GetTextureSlot(const aiMaterial* mat, aiTextureType type)
{
    TextureSlot slot;
    slot.path = GetTexturePath(mat, type);
    int uvSet = 0;
    if (!slot.path.empty() && mat->Get(AI_MATKEY_UVWSRC(type, 0), uvSet) == AI_SUCCESS)
        slot.uvSet = static_cast<uint8_t>((std::clamp)(uvSet, 0, 2));
    return slot;
}

// Roughness / metallic / specular workflow detection from typed Assimp slots
// only (never UNKNOWN or filename guesses):
//  - glTF metallic-roughness: Assimp reports the packed texture as both
//    DIFFUSE_ROUGHNESS and METALNESS (same path) -> G=roughness, B=metallic.
//  - glTF spec/gloss (KHR_materials_pbrSpecularGlossiness): Assimp puts the
//    texture in SPECULAR (RGB=specular color, A=gloss) and sets
//    AI_MATKEY_GLOSSINESS_FACTOR, which no other importer emits.
//  - UE/ORCA FBX exports: a SPECULAR slot without a glossiness factor carries the
//    packed metallic-roughness layout (content-verified: R unused, G roughness, B metallic).
//  - Texture-less materials fall back to the scalar roughness/glossiness factors.
static void ResolveRoughnessWorkflow(const aiMaterial* mat, SubMeshInfo& out)
{
    const std::string specular = GetTexturePath(mat, aiTextureType_SPECULAR);
    ai_real glossinessFactor = 1.0f;
    const bool specGloss =
        mat->Get(AI_MATKEY_GLOSSINESS_FACTOR, glossinessFactor) == AI_SUCCESS;
    if (specGloss)
        out.glossinessFactor = static_cast<float>(glossinessFactor);

    out.roughness = GetTextureSlot(mat, aiTextureType_DIFFUSE_ROUGHNESS);
    if (!out.roughness.path.empty())
    {
        if (out.roughness.path == GetTexturePath(mat, aiTextureType_METALNESS))
            out.workflow = MaterialWorkflow::PackedMR;
    }
    else if (specGloss && !specular.empty())
    {
        out.roughness = GetTextureSlot(mat, aiTextureType_SPECULAR);
        out.workflow = MaterialWorkflow::SpecularGloss;
    }
    else if (specGloss)
    {
        // Texture-less spec/gloss: approximate with the scalar MR path
        // (specular color constants are not carried through the pipeline).
        out.roughnessFactor = 1.0f - out.glossinessFactor;
    }
    else if (!specular.empty())
    {
        out.roughness = GetTextureSlot(mat, aiTextureType_SPECULAR);
        out.workflow = MaterialWorkflow::PackedMR;
    }

    ai_real roughnessFactor = 1.0f;
    if (!specGloss && mat->Get(AI_MATKEY_ROUGHNESS_FACTOR, roughnessFactor) == AI_SUCCESS)
        out.roughnessFactor = static_cast<float>(roughnessFactor);
}

static void DetectAlphaMode(const aiMaterial* mat, SubMeshInfo& out)
{
    aiString alphaStr;
    if (mat->Get(AI_MATKEY_GLTF_ALPHAMODE, alphaStr) == AI_SUCCESS)
    {
        if (strcmp(alphaStr.C_Str(), "MASK") == 0)
            out.alphaMode = AlphaMode::Cutout;
        else if (strcmp(alphaStr.C_Str(), "BLEND") == 0)
            out.alphaMode = AlphaMode::Transparent;
    }
    else
    {
        // FBX fallback: if an opacity texture exists or opacity < 1, treat as cutout
        aiString opacityTex;
        float opacity = 1.0f;
        mat->Get(AI_MATKEY_OPACITY, opacity);

        if (mat->GetTexture(aiTextureType_OPACITY, 0, &opacityTex) == AI_SUCCESS)
            out.alphaMode = AlphaMode::Cutout;
        else if (opacity < 0.99f)
            out.alphaMode = AlphaMode::Transparent;
    }

    float cutoff = 0.5f;
    if (mat->Get(AI_MATKEY_GLTF_ALPHACUTOFF, cutoff) == AI_SUCCESS)
        out.alphaCutoff = cutoff;
}

static void ExtractSubMeshMaterial(const aiMaterial* mat, SubMeshInfo& out)
{
    // Base color: prefer PBR slot, fall back to legacy diffuse.
    out.albedo = GetTextureSlot(mat, aiTextureType_BASE_COLOR);
    if (out.albedo.path.empty())
        out.albedo = GetTextureSlot(mat, aiTextureType_DIFFUSE);

    out.normal = GetTextureSlot(mat, aiTextureType_NORMALS);

    ResolveRoughnessWorkflow(mat, out);

    out.emissive = GetTextureSlot(mat, aiTextureType_EMISSIVE);
    if (out.emissive.path.empty())
        out.emissive = GetTextureSlot(mat, aiTextureType_EMISSION_COLOR);

    // glTF occlusion arrives as LIGHTMAP from Assimp's glTF reader (without its strength).
    out.occlusion = GetTextureSlot(mat, aiTextureType_AMBIENT_OCCLUSION);
    if (out.occlusion.path.empty())
        out.occlusion = GetTextureSlot(mat, aiTextureType_LIGHTMAP);

    DetectAlphaMode(mat, out);
}

// World transforms per mesh index, gathered from the node hierarchy. A mesh
// referenced by several nodes gets one entry per instance.
static void CollectNodeTransforms(const aiNode* node, const aiMatrix4x4& parent,
                                  std::vector<std::vector<aiMatrix4x4>>& out)
{
    const aiMatrix4x4 world = parent * node->mTransformation;
    for (uint32_t i = 0; i < node->mNumMeshes; ++i)
        out[node->mMeshes[i]].push_back(world);
    for (uint32_t i = 0; i < node->mNumChildren; ++i)
        CollectNodeTransforms(node->mChildren[i], world, out);
}

static uint32_t PackColorRGBA8(float r, float g, float b, float a)
{
    const auto toByte = [](float x) -> uint32_t {
        const float clamped = x > 0.0f ? (x < 1.0f ? x : 1.0f) : 0.0f;
        return static_cast<uint32_t>(clamped * 255.0f + 0.5f);
    };
    return toByte(r) | (toByte(g) << 8) | (toByte(b) << 16) | (toByte(a) << 24);
}

static MeshVertex ReadVertex(const aiMesh* mesh, uint32_t v,
                             const aiMatrix4x4& world, const aiMatrix3x3& normalMat,
                             bool applyTransform)
{
    aiVector3D pos = mesh->mVertices[v];
    aiVector3D n   = mesh->mNormals    ? mesh->mNormals[v]    : aiVector3D(0, 1, 0);
    aiVector3D t   = mesh->mTangents   ? mesh->mTangents[v]   : aiVector3D(1, 0, 0);
    aiVector3D b   = mesh->mBitangents ? mesh->mBitangents[v] : aiVector3D(0, 1, 0);
    const aiVector3D uv  = mesh->mTextureCoords[0] ? mesh->mTextureCoords[0][v]
                                                   : aiVector3D(0, 0, 0);
    const aiVector3D uv1 = mesh->mTextureCoords[1] ? mesh->mTextureCoords[1][v] : uv;
    const aiVector3D uv2 = mesh->mTextureCoords[2] ? mesh->mTextureCoords[2][v] : uv;
    if (applyTransform)
    {
        pos = world * pos;
        n   = (normalMat * n).NormalizeSafe();
        t   = (normalMat * t).NormalizeSafe();
        b   = (normalMat * b).NormalizeSafe();
    }
    MeshVertex vtx;
    vtx.x = pos.x;  vtx.y = pos.y;  vtx.z = pos.z;
    vtx.nx = n.x;   vtx.ny = n.y;   vtx.nz = n.z;
    vtx.u = uv.x;   vtx.v = uv.y;
    vtx.tx = t.x;   vtx.ty = t.y;   vtx.tz = t.z;
    vtx.bx = b.x;   vtx.by = b.y;   vtx.bz = b.z;
    vtx.u1 = uv1.x; vtx.v1 = uv1.y;
    vtx.u2 = uv2.x; vtx.v2 = uv2.y;
    if (mesh->mColors[0])
    {
        const aiColor4D& c = mesh->mColors[0][v];
        vtx.color = PackColorRGBA8(c.r, c.g, c.b, c.a);
    }
    return vtx;
}

// Appends one Assimp mesh instance to the contiguous source streams. The progress
// callback maps the submesh range onto [0.8, 1.0] of the overall import; returning
// false cancels.
static bool ReadSubMesh(const aiScene* scene, uint32_t m, const aiMatrix4x4& world,
                        const Mesh::ImportProgressCallback& progress,
                        MeshSourceData& output)
{
    const aiMesh* mesh = scene->mMeshes[m];
    const float meshCount = static_cast<float>(scene->mNumMeshes);

    const bool applyTransform = !world.IsIdentity();
    aiMatrix3x3 normalMat(world);
    const float det = normalMat.Determinant();
    if (applyTransform)
        normalMat.Inverse().Transpose();
    const bool flipWinding = det < 0.0f;

    MeshSubMeshSource record;
    record.firstVertex = static_cast<uint32_t>(output.vertices.size());
    record.vertexCount = mesh->mNumVertices;
    for (uint32_t v = 0; v < mesh->mNumVertices; ++v)
    {
        if ((v & 0x3ffu) == 0 && progress &&
            !progress(0.8f + 0.2f * (static_cast<float>(m) +
                      0.5f * static_cast<float>(v) / static_cast<float>(mesh->mNumVertices)) /
                      meshCount))
            return false;

        const MeshVertex vtx = ReadVertex(mesh, v, world, normalMat, applyTransform);
        output.vertices.push_back(vtx);
        output.bounds.Expand({ vtx.x, vtx.y, vtx.z });
        record.bounds.Expand({ vtx.x, vtx.y, vtx.z });
    }

    record.firstIndex = static_cast<uint32_t>(output.indices.size());
    for (uint32_t f = 0; f < mesh->mNumFaces; ++f)
    {
        if ((f & 0x3ffu) == 0 && progress &&
            !progress(0.8f + 0.2f * (static_cast<float>(m) + 0.5f +
                      0.5f * static_cast<float>(f) / static_cast<float>(mesh->mNumFaces)) /
                      meshCount))
            return false;

        const aiFace& face = mesh->mFaces[f];
        if (flipWinding && face.mNumIndices == 3)
        {
            output.indices.push_back(face.mIndices[2]);
            output.indices.push_back(face.mIndices[1]);
            output.indices.push_back(face.mIndices[0]);
        }
        else
        {
            for (uint32_t i = 0; i < face.mNumIndices; ++i)
                output.indices.push_back(face.mIndices[i]);
        }
    }
    record.indexCount = static_cast<uint32_t>(output.indices.size() - record.firstIndex);

    if (mesh->mMaterialIndex < scene->mNumMaterials)
        ExtractSubMeshMaterial(scene->mMaterials[mesh->mMaterialIndex], record.material);
    output.subMeshes.push_back(std::move(record));
    return true;
}

std::string Mesh::SourceDirectory(const std::string& path)
{
    const size_t pos = path.find_last_of("/\\");
    return pos != std::string::npos ? path.substr(0, pos + 1) : std::string();
}

static bool ImportAssimp(const char* path, MeshSourceData& output,
                         const Mesh::ImportProgressCallback& progress, std::string* error)
{
    if (progress && !progress(0.0f))
        return false;

    Assimp::Importer importer;
    importer.SetIOHandler(new DependencyTrackingIOSystem(output.sourceFiles));
    if (progress)
        importer.SetProgressHandler(new ResponsiveProgressHandler(progress));

    const aiScene* scene = importer.ReadFile(path,
        aiProcess_Triangulate          |
        aiProcess_GenSmoothNormals     |
        aiProcess_ConvertToLeftHanded  |
        aiProcess_FlipUVs              |
        aiProcess_JoinIdenticalVertices |
        aiProcess_CalcTangentSpace);

    if (!scene || (scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || !scene->mRootNode)
    {
        if (error) *error = importer.GetErrorString();
        SE_LOG_ERROR("Mesh::Load '%s': %s", path, importer.GetErrorString());
        return false;
    }

    output.sourceFiles.push_back(std::filesystem::path(path).lexically_normal().generic_string());
    std::sort(output.sourceFiles.begin(), output.sourceFiles.end());
    output.sourceFiles.erase(std::unique(output.sourceFiles.begin(), output.sourceFiles.end()),
                             output.sourceFiles.end());

    // Callers resolve relative texture paths against this directory.
    output.directory = Mesh::SourceDirectory(path);
    output.bounds = AABB{};

    // Bake node placement into vertices (glTF and FBX position meshes via nodes).
    std::vector<std::vector<aiMatrix4x4>> nodeTransforms(scene->mNumMeshes);
    CollectNodeTransforms(scene->mRootNode, aiMatrix4x4(), nodeTransforms);

    uint64_t totalVertices = 0;
    uint64_t totalIndices = 0;
    size_t totalSubMeshes = 0;
    for (uint32_t m = 0; m < scene->mNumMeshes; ++m)
    {
        const size_t instances = (std::max)(size_t(1), nodeTransforms[m].size());
        totalVertices += uint64_t(scene->mMeshes[m]->mNumVertices) * instances;
        totalIndices += uint64_t(scene->mMeshes[m]->mNumFaces) * 3 * instances;
        totalSubMeshes += instances;
    }
    if (totalVertices > UINT32_MAX || totalIndices > UINT32_MAX)
    {
        const char* message = "mesh exceeds 2^32 vertices or indices";
        if (error) *error = message;
        SE_LOG_ERROR("Mesh::Load '%s': %s", path, message);
        return false;
    }
    output.vertices.reserve(static_cast<size_t>(totalVertices));
    output.indices.reserve(static_cast<size_t>(totalIndices));
    output.subMeshes.reserve(totalSubMeshes);

    for (uint32_t m = 0; m < scene->mNumMeshes; ++m)
    {
        if (progress && !progress(0.8f + 0.2f * static_cast<float>(m) /
                                 static_cast<float>(scene->mNumMeshes)))
            return false;

        // Unreferenced meshes keep identity placement; instanced meshes are duplicated.
        if (nodeTransforms[m].empty())
            nodeTransforms[m].push_back(aiMatrix4x4());

        for (const aiMatrix4x4& world : nodeTransforms[m])
            if (!ReadSubMesh(scene, m, world, progress, output))
                return false;
    }

    if (progress && !progress(1.0f))
        return false;
    SE_LOG_INFO("Mesh imported: '%s' — %zu sub-mesh(es)", path, output.subMeshes.size());
    return true;
}

MeshImporter Mesh::ResolveImporter(const std::string& path, MeshImporter importer)
{
    if (importer != MeshImporter::Auto)
        return importer;
    const size_t dot = path.find_last_of("./\\");
    std::string extension = dot != std::string::npos && path[dot] == '.' ? path.substr(dot) : std::string();
    for (char& c : extension)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return extension == ".gltf" || extension == ".glb" ? MeshImporter::Gltf : MeshImporter::Assimp;
}

bool Mesh::Import(const char* path, MeshSourceData& output,
                  const ImportProgressCallback& progress, std::string* error,
                  MeshImporter importer)
{
    output = {};
    return ResolveImporter(path, importer) == MeshImporter::Gltf
        ? ImportGltf(path, output, progress, error)
        : ImportAssimp(path, output, progress, error);
}

Rhi::GeometryPtr CreateGeometry(Rhi::Device& device, const MeshVertex* vertices, size_t vertexCount,
                                const uint32_t* indices, size_t indexCount)
{
    std::vector<MeshVertexPos>   positions(vertexCount);
    std::vector<MeshVertexAttrs> attrs(vertexCount);
    for (size_t i = 0; i < vertexCount; ++i)
    {
        const MeshVertex& v = vertices[i];
        positions[i] = { v.x, v.y, v.z };
        attrs[i]     = { v.nx, v.ny, v.nz, v.u, v.v, v.tx, v.ty, v.tz,
                         v.bx, v.by, v.bz, v.u1, v.v1, v.u2, v.v2, v.color };
    }
    return device.Geometries().Create(positions.data(), attrs.data(), static_cast<uint32_t>(vertexCount), indices,
                                      static_cast<uint32_t>(indexCount));
}

namespace {

// Splits order[0, count) at the median of the longest axis until each cluster is small;
// clusterOf[i] becomes the cluster of instance i.
void BuildInstanceClusters(const std::vector<MeshInstance>& instances, uint32_t* order, size_t count,
                           std::vector<uint32_t>& clusterOf, std::vector<AABB>& clusters)
{
    constexpr size_t k_clusterSize = 64;
    AABB bounds;
    for (size_t i = 0; i < count; ++i)
    {
        bounds.Expand(instances[order[i]].bounds.min);
        bounds.Expand(instances[order[i]].bounds.max);
    }
    if (count <= k_clusterSize)
    {
        for (size_t i = 0; i < count; ++i)
            clusterOf[order[i]] = static_cast<uint32_t>(clusters.size());
        clusters.push_back(bounds);
        return;
    }
    const DirectX::XMFLOAT3 size = bounds.Extents();
    float DirectX::XMFLOAT3::* const axis = size.x >= size.y && size.x >= size.z ? &DirectX::XMFLOAT3::x
        : (size.y >= size.z ? &DirectX::XMFLOAT3::y : &DirectX::XMFLOAT3::z);
    const size_t half = count / 2;
    std::nth_element(order, order + half, order + count, [&instances, axis](uint32_t a, uint32_t b) {
        const AABB& x = instances[a].bounds;
        const AABB& y = instances[b].bounds;
        return x.min.*axis + x.max.*axis < y.min.*axis + y.max.*axis;
    });
    BuildInstanceClusters(instances, order, half, clusterOf, clusters);
    BuildInstanceClusters(instances, order + half, count - half, clusterOf, clusters);
}

} // namespace

void Mesh::UploadInstances(const MeshSourceData& source)
{
    m_instanceClusters.clear();
    if (source.instances.empty())
        return;
    std::vector<uint32_t> order(source.instances.size()), clusterOf(source.instances.size());
    std::iota(order.begin(), order.end(), 0u);
    BuildInstanceClusters(source.instances, order.data(), order.size(), clusterOf, m_instanceClusters);

    for (size_t s = 0; s < m_subMeshes.size(); ++s)
    {
        const MeshSubMeshSource& input = source.subMeshes[s];
        SubMesh& sm = m_subMeshes[s];
        order.resize(input.instanceCount);
        std::iota(order.begin(), order.end(), input.firstInstance);
        std::sort(order.begin(), order.end(),
                  [&clusterOf](uint32_t a, uint32_t b) { return clusterOf[a] < clusterOf[b]; });
        sm.instances.reserve(order.size());
        for (const uint32_t i : order)
        {
            if (sm.runs.empty() || sm.runs.back().cluster != clusterOf[i])
                sm.runs.push_back({ clusterOf[i], static_cast<uint32_t>(sm.instances.size()), 0 });
            ++sm.runs.back().count;
            sm.instances.push_back(source.instances[i]);
        }
    }
}

bool Mesh::Upload(Rhi::Device& device, MeshSourceData&& source, bool dynamicVertices)
{
    m_subMeshes.clear();
    m_rayMeshes.clear();
    m_subMeshes.reserve(source.subMeshes.size());
    for (auto& input : source.subMeshes)
    {
        SubMesh sm;
        sm.geometry = CreateGeometry(device, source.vertices.data() + input.firstVertex, input.vertexCount,
                                     source.indices.data() + input.firstIndex, input.indexCount);
        if (!sm.geometry)
            return false;
        sm.drawIndexCount = input.indexCount;
        sm.info = std::move(input.material);
        sm.bounds = input.bounds;
        if (sm.info.billboard && device.RayTracing())
        {
            const MeshVertex* vertices = source.vertices.data() + input.firstVertex;
            const uint32_t* indices = source.indices.data() + input.firstIndex;
            sm.rayPositions.resize(size_t(input.vertexCount) * 2);
            for (uint32_t v = 0; v < input.vertexCount; ++v)
            {
                const MeshVertex& s = vertices[v]; // (u2, v2): side and up from the base point
                sm.rayPositions[v] = { s.x + s.u2, s.y + s.v2, s.z };
                sm.rayPositions[input.vertexCount + v] = { s.x, s.y + s.v2, s.z + s.u2 };
            }
            sm.rayIndices.assign(indices, indices + input.indexCount);
            for (uint32_t i = 0; i < input.indexCount; ++i)
                sm.rayIndices.push_back(indices[i] + input.vertexCount);
        }
        else if (dynamicVertices && device.RayTracing())
        {
            sm.rayPositions.reserve(input.vertexCount);
            for (uint32_t v = 0; v < input.vertexCount; ++v)
            {
                const MeshVertex& s = source.vertices[input.firstVertex + v];
                sm.rayPositions.push_back({ s.x, s.y, s.z });
            }
            const uint32_t* indices = source.indices.data() + input.firstIndex;
            sm.rayIndices.assign(indices, indices + input.indexCount);
        }
        m_subMeshes.push_back(std::move(sm));
    }
    UploadInstances(source);
    m_directory = std::move(source.directory);
    m_bounds = source.bounds;
    return true;
}

void Mesh::UpdateVertices(Rhi::Device& device, uint32_t index, const MeshVertexPos* positions,
                          const MeshVertexAttrs* attrs, uint32_t vertexCount, const AABB& bounds)
{
    SubMesh& changed = m_subMeshes[index];
    changed.geometry->Update(device, 0, positions, attrs, vertexCount);
    changed.bounds = bounds;
    if (!changed.rayPositions.empty())
        changed.rayPositions.assign(positions, positions + vertexCount);
    m_rayMeshes.clear();
    m_bounds = {};
    for (const SubMesh& sm : m_subMeshes)
    {
        m_bounds.Expand(sm.bounds.min);
        m_bounds.Expand(sm.bounds.max);
    }
}

bool Mesh::CreateDynamicQuadMesh(Rhi::Device& device, uint32_t maxQuads, const SubMeshInfo& info)
{
    m_subMeshes.clear();
    m_rayMeshes.clear();
    if (maxQuads == 0)
        return false;
    std::vector<uint32_t> indices(static_cast<size_t>(maxQuads) * 6);
    for (uint32_t q = 0; q < maxQuads; ++q)
    {
        const uint32_t v = q * 4;
        const size_t i = static_cast<size_t>(q) * 6;
        indices[i + 0] = v + 0;
        indices[i + 1] = v + 1;
        indices[i + 2] = v + 2;
        indices[i + 3] = v + 0;
        indices[i + 4] = v + 2;
        indices[i + 5] = v + 3;
    }
    SubMesh sm;
    sm.geometry = device.Geometries().Create(nullptr, nullptr, maxQuads * 4, indices.data(), static_cast<uint32_t>(indices.size()));
    if (!sm.geometry)
        return false;
    sm.drawIndexCount = 0;
    sm.info = info;
    sm.bounds = {};
    m_subMeshes.push_back(std::move(sm));
    m_directory.clear();
    m_bounds = {};
    return true;
}

void Mesh::UpdateDynamicVertices(Rhi::Device& device, uint32_t firstVertex, const MeshVertexPos* positions,
                                 const MeshVertexAttrs* attrs, uint32_t vertexCount)
{
    m_subMeshes[0].geometry->Update(device, firstVertex, positions, attrs, vertexCount);
}

void Mesh::SetDynamicRange(uint32_t activeIndexCount, const AABB& bounds)
{
    SubMesh& sm = m_subMeshes[0];
    sm.drawIndexCount = (std::min)(activeIndexCount, sm.geometry->IndexCount());
    sm.bounds = bounds;
    m_bounds = bounds;
}

const RayMesh& Mesh::GetRayMesh(Rhi::Device& device, const std::vector<RayVisibility>& visibility) const
{
    for (const auto& [key, mesh] : m_rayMeshes)
        if (key == visibility)
            return mesh;
    RayMesh mesh;
    RayMesh::Group once;
    std::vector<Rhi::RayTriangles> onceTriangles;
    const auto finish = [&](RayMesh::Group&& group, const std::vector<Rhi::RayTriangles>& triangles) {
        if (group.parts.empty())
            return;
        group.structure = device.CreateRayMesh(triangles, "ray mesh");
        if (group.structure)
            mesh.groups.push_back(std::move(group));
    };
    for (uint32_t i = 0; i < m_subMeshes.size(); ++i)
    {
        const SubMesh& sm = m_subMeshes[i];
        if (visibility[i] == RayVisibility::None)
            continue;
        Rhi::RayTriangles triangles = sm.geometry->Triangles(visibility[i] == RayVisibility::Opaque);
        const RayMesh::Part part = { i, sm.geometry->IndexCount() / 3, device.Address(triangles.positions),
                                     device.Address(sm.geometry->Attributes()), device.Address(triangles.indices) };
        if (!sm.rayPositions.empty()) // read by the build only, so this frame's memory will do
        {
            triangles.positions = device.Upload(sm.rayPositions.data(), sm.rayPositions.size() * sizeof(MeshVertexPos), Rhi::Usage::RayTracing);
            triangles.indices = device.Upload(sm.rayIndices.data(), sm.rayIndices.size() * sizeof(uint32_t), Rhi::Usage::RayTracing);
            if (!triangles.positions.buffer || !triangles.indices.buffer)
                continue;
        }
        if (sm.instances.empty())
        {
            once.parts.push_back(part);
            onceTriangles.push_back(triangles);
        }
        else
            finish({ nullptr, { part } }, { triangles });
    }
    finish(std::move(once), onceTriangles);
    return m_rayMeshes.emplace_back(visibility, std::move(mesh)).second;
}

void Mesh::DrawSubMesh(Rhi::CommandList& commands, uint32_t index, uint32_t instanceCount, uint32_t firstInstance,
                       bool positionOnly) const
{
    const SubMesh& sm = m_subMeshes[index];
    if (sm.drawIndexCount == 0)
        return;
    sm.geometry->Draw(commands, sm.drawIndexCount, instanceCount, firstInstance, positionOnly);
}

} // namespace SE
