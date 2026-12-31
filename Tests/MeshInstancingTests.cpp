// EXT_mesh_gpu_instancing: a mesh placed by an instancing node must be the same surface as
// one ordinary node per placement, through import, the mesh cache and level colliders.
#include "Engine/Assets/MeshCache.h"
#include "Engine/Physics/PhysicsWorld.h"
#include "Engine/Renderer/Mesh.h"
#include "Engine/Scene/LevelLoadOperation.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace DirectX;
namespace fs = std::filesystem;

namespace {

void Require(bool value, const char* message)
{
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    std::exit(1);
}

struct Placement { float t[3], r[4], s[3]; };

// Rigid, evenly scaled, rotated and unevenly scaled placements, then two mirrored ones.
const std::vector<Placement> k_placements = {
    { { 0, 0, 0 }, { 0, 0, 0, 1 }, { 1, 1, 1 } },
    { { 10, 2, -5 }, { 0, 0.70710678f, 0, 0.70710678f }, { 2, 2, 2 } },
    { { -7, 1, 30 }, { 0.5f, 0.5f, 0.5f, 0.5f }, { 1, 1, 1 } },
    { { 40, 0, 0 }, { 0, 0.38268343f, 0, 0.92387953f }, { 1, 3, 1 } },
    { { 20, 0, 0 }, { 0, 0, 0, 1 }, { -1, 1, 1 } },
    { { -20, 3, 9 }, { 0.5f, 0.5f, 0.5f, 0.5f }, { 2, 1, -3 } },
};
constexpr uint32_t k_upright = 4;

std::string Floats(const float* values, int count)
{
    std::string text = "[";
    for (int i = 0; i < count; ++i)
        text += (i ? "," : "") + std::to_string(values[i]);
    return text + "]";
}

// A lopsided tetrahedron under a rotated, translated parent node. The instanced file also has a
// coarser level of detail (MSFT_lod): a node outside the scene that must not be drawn.
void WriteGltf(const fs::path& path, bool instanced)
{
    const float positions[] = { 0, 0, 0,  2, 0, 0,  0, 1, 0,  0, 0, 3 };
    const float normals[]   = { 0, -1, 0,  0.6f, 0, 0.8f,  0, 1, 0,  0, 0, 1 };
    const uint32_t indices[] = { 0, 2, 1,  0, 1, 3,  0, 3, 2,  1, 2, 3 };
    std::ofstream bin(fs::path(path).replace_extension(".bin"), std::ios::binary);
    const auto write = [&](const void* data, size_t bytes) {
        bin.write(static_cast<const char*>(data), static_cast<std::streamsize>(bytes));
    };
    write(positions, sizeof(positions));
    write(normals, sizeof(normals));
    write(indices, sizeof(indices));
    for (const Placement& p : k_placements) write(p.t, sizeof(p.t));
    for (const Placement& p : k_placements) write(p.r, sizeof(p.r));
    for (const Placement& p : k_placements) write(p.s, sizeof(p.s));

    const std::string n = std::to_string(k_placements.size());
    const auto view = [](size_t offset, size_t bytes) {
        return "{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) + ",\"byteLength\":" + std::to_string(bytes) + "}";
    };
    const size_t count = k_placements.size();
    std::string children, nodes;
    if (instanced)
    {
        children = "1";
        const std::string placed = "\"EXT_mesh_gpu_instancing\":{\"attributes\":"
                                   "{\"TRANSLATION\":3,\"ROTATION\":4,\"SCALE\":5}}";
        nodes = ",{\"mesh\":0,\"extensions\":{" + placed + ",\"MSFT_lod\":{\"ids\":[2]}}},"
                "{\"mesh\":1,\"extensions\":{" + placed + "}}";
    }
    else
        for (size_t i = 0; i < count; ++i)
        {
            const Placement& p = k_placements[i];
            children += (i ? "," : "") + std::to_string(i + 1);
            nodes += ",{\"mesh\":0,\"translation\":" + Floats(p.t, 3) + ",\"rotation\":" + Floats(p.r, 4) +
                     ",\"scale\":" + Floats(p.s, 3) + "}";
        }
    const std::string mesh = "{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1},\"indices\":2}]}";
    std::ofstream(path) <<
        "{\"asset\":{\"version\":\"2.0\"},\"extensionsUsed\":[\"EXT_mesh_gpu_instancing\"],"
        "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
        "\"nodes\":[{\"translation\":[100,5,-50],\"rotation\":[0,0.38268343,0,0.92387953],\"children\":[" << children << "]}" << nodes << "],"
        "\"meshes\":[" << mesh << (instanced ? "," + mesh : "") << "],"
        "\"buffers\":[{\"uri\":\"" << fs::path(path).replace_extension(".bin").filename().string() <<
        "\",\"byteLength\":" << 144 + count * 40 << "}],"
        "\"bufferViews\":[" << view(0, 48) << "," << view(48, 48) << "," << view(96, 48) << ","
        << view(144, count * 12) << "," << view(144 + count * 12, count * 16) << "," << view(144 + count * 28, count * 12) << "],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[2,1,3]},"
        "{\"bufferView\":1,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},"
        "{\"bufferView\":2,\"componentType\":5125,\"count\":12,\"type\":\"SCALAR\"},"
        "{\"bufferView\":3,\"componentType\":5126,\"count\":" << n << ",\"type\":\"VEC3\"},"
        "{\"bufferView\":4,\"componentType\":5126,\"count\":" << n << ",\"type\":\"VEC4\"},"
        "{\"bufferView\":5,\"componentType\":5126,\"count\":" << n << ",\"type\":\"VEC3\"}]}";
}

struct Corner { XMFLOAT3 position, normal, tangent, bitangent; };
using Triangle = std::array<Corner, 3>;

// Every triangle in mesh space, instances expanded as the vertex shader does.
std::vector<Triangle> Triangles(const SE::MeshSourceData& data)
{
    std::vector<Triangle> out;
    for (const SE::MeshSubMeshSource& sub : data.subMeshes)
        for (uint32_t i = 0; i < (std::max)(sub.instanceCount, 1u); ++i)
        {
            const XMMATRIX m = sub.instanceCount
                ? XMLoadFloat4x4(&data.instances[sub.firstInstance + i].transform) : XMMatrixIdentity();
            const XMMATRIX normalMatrix(XMVector3Cross(m.r[1], m.r[2]), XMVector3Cross(m.r[2], m.r[0]),
                                        XMVector3Cross(m.r[0], m.r[1]), g_XMIdentityR3);
            for (uint32_t k = 0; k < sub.indexCount; k += 3)
            {
                Triangle& triangle = out.emplace_back();
                for (uint32_t c = 0; c < 3; ++c)
                {
                    const SE::MeshVertex& v = data.vertices[sub.firstVertex + data.indices[sub.firstIndex + k + c]];
                    XMStoreFloat3(&triangle[c].position, XMVector3Transform(XMVectorSet(v.x, v.y, v.z, 1), m));
                    XMStoreFloat3(&triangle[c].normal,
                                  XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(v.nx, v.ny, v.nz, 0), normalMatrix)));
                    XMStoreFloat3(&triangle[c].tangent, XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(v.tx, v.ty, v.tz, 0), m)));
                    XMStoreFloat3(&triangle[c].bitangent, XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(v.bx, v.by, v.bz, 0), m)));
                }
            }
        }
    return out;
}

bool Near(const XMFLOAT3& a, const XMFLOAT3& b)
{
    return std::fabs(a.x - b.x) < 1e-3f && std::fabs(a.y - b.y) < 1e-3f && std::fabs(a.z - b.z) < 1e-3f;
}

// Same corners in the same winding order.
bool SameTriangle(const Triangle& a, const Triangle& b)
{
    for (int c = 0; c < 3; ++c)
        if (!Near(a[c].position, b[c].position) || !Near(a[c].normal, b[c].normal) ||
            !Near(a[c].tangent, b[c].tangent) || !Near(a[c].bitangent, b[c].bitangent))
            return false;
    return true;
}

void RequireSameSurface(const SE::MeshSourceData& a, const SE::MeshSourceData& b)
{
    const std::vector<Triangle> x = Triangles(a), y = Triangles(b);
    Require(x.size() == y.size() && !x.empty(), "triangle counts differ");
    for (const Triangle& triangle : x)
        Require(std::any_of(y.begin(), y.end(), [&](const Triangle& t) { return SameTriangle(triangle, t); }),
                "a placed triangle (position, normal, tangents or winding) differs from the ordinary node's");
    Require(Near(a.bounds.min, b.bounds.min) && Near(a.bounds.max, b.bounds.max), "mesh bounds differ");
}

void TestImport(const SE::MeshSourceData& instanced, const SE::MeshSourceData& nodes)
{
    Require(nodes.instances.empty(), "ordinary nodes stay baked");
    Require(instanced.instances.size() == k_placements.size(), "every placement is an instance");
    Require(instanced.subMeshes.size() == 2 && instanced.subMeshes[0].instanceCount == k_upright,
            "one submesh for upright placements and one for mirrored ones");
    Require(instanced.vertices.size() * k_placements.size() == nodes.vertices.size() * 2,
            "placements share their submesh's vertices");
    RequireSameSurface(instanced, nodes);

    for (const SE::MeshInstance& instance : instanced.instances)
        Require(XMVectorGetX(XMMatrixDeterminant(XMLoadFloat4x4(&instance.transform))) > 0.0f,
                "no placement reverses the winding");
    for (const SE::MeshSubMeshSource& sub : instanced.subMeshes)
    {
        SE::AABB all;
        for (uint32_t i = 0; i < sub.instanceCount; ++i)
        {
            const SE::AABB& bounds = instanced.instances[sub.firstInstance + i].bounds;
            all.Expand(bounds.min);
            all.Expand(bounds.max);
        }
        Require(Near(all.min, sub.bounds.min) && Near(all.max, sub.bounds.max), "submesh bounds enclose its placements");
    }
}

// Without a scene every node is drawn, where it stands.
void TestNoScene(const std::string& nodesPath, const SE::MeshSourceData& nodes)
{
    std::ifstream in(nodesPath);
    std::string text((std::istreambuf_iterator<char>(in)), {});
    const std::string scenes = "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],";
    text.erase(text.find(scenes), scenes.size());
    const std::string path = fs::path(nodesPath).replace_filename("no_scene.gltf").string();
    std::ofstream(path) << text;
    SE::MeshSourceData loose;
    Require(SE::Mesh::Import(path.c_str(), loose), "glTF without a scene imports");
    RequireSameSurface(loose, nodes);
}

void TestCache(const fs::path& directory, const std::string& path, const SE::MeshSourceData& imported)
{
    const SE::MeshCache cache((directory / "cache").string());
    SE::MeshSourceData first, cooked;
    bool hit = true;
    Require(cache.Load(path, first, {}, nullptr, &hit) && !hit, "first load imports");
    Require(cache.Load(path, cooked, {}, nullptr, &hit) && hit, "second load hits the cache");
    Require(cooked.instances.size() == imported.instances.size(), "the cache keeps the placements");
    RequireSameSurface(cooked, imported);
}

void TestCollider(const SE::MeshSourceData& instanced, const SE::MeshSourceData& nodes)
{
    SE::PhysicsWorld a, b;
    a.AddStaticMesh(SE::BuildLevelMeshCollider(instanced, nullptr), {}, {}, { 1, 1, 1 });
    b.AddStaticMesh(SE::BuildLevelMeshCollider(nodes, nullptr), {}, {}, { 1, 1, 1 });
    int hits = 0;
    for (float x = nodes.bounds.min.x; x < nodes.bounds.max.x; x += 0.37f)
        for (float z = nodes.bounds.min.z; z < nodes.bounds.max.z; z += 0.37f)
        {
            SE::Ray down;
            down.origin = { x, 100.0f, z };
            down.direction = { 0, -1, 0 };
            SE::PhysicsWorld::RaycastHit hitA, hitB;
            const bool didA = a.Raycast(down, hitA), didB = b.Raycast(down, hitB);
            Require(didA == didB && (!didA || Near(hitA.point, hitB.point)), "colliders differ");
            hits += didA;
        }
    Require(hits > 20, "the collider sweep hits the placements");
}

} // namespace

int main()
{
    const fs::path directory = fs::temp_directory_path() / "FoxEngineMeshInstancing";
    fs::remove_all(directory);
    fs::create_directories(directory);
    const std::string instancedPath = (directory / "instanced.gltf").string();
    const std::string nodesPath = (directory / "nodes.gltf").string();
    WriteGltf(instancedPath, true);
    WriteGltf(nodesPath, false);

    SE::MeshSourceData instanced, nodes;
    Require(SE::Mesh::Import(instancedPath.c_str(), instanced), "instanced glTF imports");
    Require(SE::Mesh::Import(nodesPath.c_str(), nodes), "plain glTF imports");
    TestImport(instanced, nodes);
    TestNoScene(nodesPath, nodes);
    TestCache(directory, instancedPath, instanced);
    TestCollider(instanced, nodes);
    fs::remove_all(directory);
    std::puts("MeshInstancingTests: all tests passed");
}
