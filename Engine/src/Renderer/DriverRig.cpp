#include "Engine/Renderer/DriverRig.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>

using namespace DirectX;

namespace SE {

namespace {

constexpr float k_minAngleChange = 0.05f; // degrees

struct Header
{
    char     magic[4];
    uint32_t version, parts, bones, poses;
    float    degreesPerPose;
    uint32_t centerPose;
};

} // namespace

bool DriverRig::Load(const std::string& path, std::string& error)
{
    std::ifstream file(path, std::ios::binary);
    const std::vector<char> bytes{ std::istreambuf_iterator<char>(file), {} };
    size_t at = 0;
    const auto read = [&bytes, &at](void* target, size_t size) {
        if (bytes.size() - at < size)
            return false;
        std::memcpy(target, bytes.data() + at, size);
        at += size;
        return true;
    };
    error = path + ": not a driver rig, or cut short";
    Header header = {};
    if (!read(&header, sizeof(header)) || std::memcmp(header.magic, "FXRG", 4) != 0 || header.version != 1 ||
        header.poses == 0 || header.centerPose >= header.poses || !(header.degreesPerPose > 0.0f))
        return false;
    for (uint32_t p = 0; p < header.parts; ++p)
    {
        uint32_t counts[2] = {};
        if (!read(counts, sizeof(counts)) ||
            bytes.size() - at < counts[0] * sizeof(Vertex) + counts[1] * sizeof(uint32_t))
            return false;
        Part part;
        part.vertices.resize(counts[0]);
        part.indices.resize(counts[1]);
        read(part.vertices.data(), counts[0] * sizeof(Vertex));
        read(part.indices.data(), counts[1] * sizeof(uint32_t));
        for (const uint32_t index : part.indices)
            if (index >= counts[0])
                return false;
        for (const Vertex& v : part.vertices)
            if ((std::max)({ v.bone[0], v.bone[1], v.bone[2] }) >= header.bones)
                return false;
        m_parts.push_back(std::move(part));
    }
    m_poses.resize(static_cast<size_t>(header.poses) * header.bones);
    if (!read(m_poses.data(), m_poses.size() * sizeof(XMFLOAT4X3)))
        return false;
    m_boneCount      = header.bones;
    m_poseCount      = header.poses;
    m_centerPose     = header.centerPose;
    m_degreesPerPose = header.degreesPerPose;
    error.clear();
    return true;
}

std::vector<XMFLOAT4X3> DriverRig::PoseAt(float degrees) const
{
    const float pose = std::clamp(static_cast<float>(m_centerPose) + degrees / m_degreesPerPose,
                                  0.0f, static_cast<float>(m_poseCount - 1));
    const uint32_t first = (std::min)(static_cast<uint32_t>(pose), m_poseCount - 1);
    const uint32_t second = (std::min)(first + 1, m_poseCount - 1);
    const float t = pose - static_cast<float>(first);
    std::vector<XMFLOAT4X3> bones(m_boneCount);
    for (uint32_t b = 0; b < m_boneCount; ++b)
    {
        const float* from = &m_poses[static_cast<size_t>(first) * m_boneCount + b].m[0][0];
        const float* to   = &m_poses[static_cast<size_t>(second) * m_boneCount + b].m[0][0];
        float* out = &bones[b].m[0][0];
        for (int i = 0; i < 12; ++i)
            out[i] = from[i] + (to[i] - from[i]) * t;
    }
    return bones;
}

void DriverRig::Skin(const Part& part, const std::vector<XMFLOAT4X3>& bones, AABB& bounds)
{
    std::vector<XMMATRIX> matrices(bones.size());
    for (size_t b = 0; b < bones.size(); ++b)
        matrices[b] = XMLoadFloat4x3(&bones[b]);
    m_positions.resize(part.vertices.size());
    m_attributes.resize(part.vertices.size());
    for (size_t i = 0; i < part.vertices.size(); ++i)
    {
        const Vertex& v = part.vertices[i];
        const float total = static_cast<float>(v.weight[0] + v.weight[1] + v.weight[2]);
        XMMATRIX m = total > 0.0f ? matrices[v.bone[0]] * (v.weight[0] / total) : matrices[v.bone[0]];
        for (int k = 1; k < 3; ++k)
            if (v.weight[k] != 0)
                m += matrices[v.bone[k]] * (v.weight[k] / total);
        const auto load = [](const float (&f)[3]) { return XMVectorSet(f[0], f[1], f[2], 0.0f); };
        XMFLOAT3 p, n, t, b;
        XMStoreFloat3(&p, XMVector3Transform(load(v.position), m));
        XMStoreFloat3(&n, XMVector3Normalize(XMVector3TransformNormal(load(v.normal), m)));
        XMStoreFloat3(&t, XMVector3Normalize(XMVector3TransformNormal(load(v.tangent), m)));
        XMStoreFloat3(&b, XMVector3Normalize(XMVector3TransformNormal(load(v.bitangent), m)));
        m_positions[i] = { p.x, p.y, p.z };
        MeshVertexAttrs& a = m_attributes[i];
        a = {};
        a.nx = n.x; a.ny = n.y; a.nz = n.z;
        a.tx = t.x; a.ty = t.y; a.tz = t.z;
        a.bx = b.x; a.by = b.y; a.bz = b.z;
        a.u = a.u1 = a.u2 = v.uv[0];
        a.v = a.v1 = a.v2 = v.uv[1];
        bounds.Expand(p);
    }
}

std::shared_ptr<Mesh> DriverRig::CreateMesh(ID3D11Device* device, const Mesh& bindPose)
{
    if (bindPose.GetSubMeshCount() != m_parts.size())
        return nullptr;
    const std::vector<XMFLOAT4X3> bones = PoseAt(0.0f);
    MeshSourceData source;
    source.directory = bindPose.GetDirectory();
    for (uint32_t s = 0; s < m_parts.size(); ++s)
    {
        const Part& part = m_parts[s];
        MeshSubMeshSource record;
        Skin(part, bones, record.bounds);
        record.firstVertex = static_cast<uint32_t>(source.vertices.size());
        record.vertexCount = static_cast<uint32_t>(part.vertices.size());
        record.firstIndex  = static_cast<uint32_t>(source.indices.size());
        record.indexCount  = static_cast<uint32_t>(part.indices.size());
        record.material    = bindPose.GetSubMeshInfo(s);
        for (size_t i = 0; i < part.vertices.size(); ++i)
        {
            const MeshVertexPos& p = m_positions[i];
            const MeshVertexAttrs& a = m_attributes[i];
            source.vertices.push_back({ p.x, p.y, p.z, a.nx, a.ny, a.nz, a.u, a.v, a.tx, a.ty, a.tz,
                                        a.bx, a.by, a.bz, a.u1, a.v1, a.u2, a.v2, a.color });
        }
        source.indices.insert(source.indices.end(), part.indices.begin(), part.indices.end());
        source.bounds.Expand(record.bounds.min);
        source.bounds.Expand(record.bounds.max);
        source.subMeshes.push_back(std::move(record));
    }
    auto mesh = std::make_shared<Mesh>();
    if (!mesh->Upload(device, std::move(source), /*dynamicVertices=*/true))
        return nullptr;
    m_angle = 0.0f;
    m_mesh = mesh;
    return mesh;
}

void DriverRig::SetAngle(ID3D11DeviceContext* ctx, float degrees)
{
    if (!m_mesh || std::fabs(degrees - m_angle) < k_minAngleChange)
        return;
    m_angle = degrees;
    const std::vector<XMFLOAT4X3> bones = PoseAt(degrees);
    for (uint32_t s = 0; s < m_parts.size(); ++s)
    {
        AABB bounds;
        Skin(m_parts[s], bones, bounds);
        m_mesh->UpdateVertices(ctx, s, m_positions.data(), m_attributes.data(),
                               static_cast<uint32_t>(m_positions.size()), bounds);
    }
}

} // namespace SE
