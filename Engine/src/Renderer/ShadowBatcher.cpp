#include "Engine/Renderer/ShadowBatcher.h"
#include "Engine/Core/Logger.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <iterator>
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

// Position-only opaque shadow input layout: slot 0 = 12 B position, slot 2 = per-instance world matrix.
constexpr D3D11_INPUT_ELEMENT_DESC k_opaqueShadowInputLayout[] = {
    { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0, D3D11_INPUT_PER_VERTEX_DATA,   0 },
    { "WORLD",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 2,  0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    { "WORLD",    1, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    { "WORLD",    2, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    { "WORLD",    3, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
};

// Cutout / billboard shadow input layout: slot 0 = position, slot 1 = MeshVertexAttrs (UV0..2), slot 2 = WORLD0..3.
constexpr D3D11_INPUT_ELEMENT_DESC k_cutoutShadowInputLayout[] = {
    { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0,  0,                                               D3D11_INPUT_PER_VERTEX_DATA,   0 },
    { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       1, static_cast<UINT>(offsetof(MeshVertexAttrs, u)),  D3D11_INPUT_PER_VERTEX_DATA,   0 },
    { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT,       1, static_cast<UINT>(offsetof(MeshVertexAttrs, u1)), D3D11_INPUT_PER_VERTEX_DATA,   0 },
    { "TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT,       1, static_cast<UINT>(offsetof(MeshVertexAttrs, u2)), D3D11_INPUT_PER_VERTEX_DATA,   0 },
    { "WORLD",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 2,  0,                                               D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    { "WORLD",    1, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 16,                                               D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    { "WORLD",    2, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 32,                                               D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    { "WORLD",    3, DXGI_FORMAT_R32G32B32A32_FLOAT, 2, 48,                                               D3D11_INPUT_PER_INSTANCE_DATA, 1 },
};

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
    if (albedo != o.albedo) return std::less<ID3D11ShaderResourceView*>()(albedo, o.albedo);
    return std::tie(uvSet, alphaCutoff, uvScale[0], uvScale[1], uvOffset[0], uvOffset[1]) <
           std::tie(o.uvSet, o.alphaCutoff, o.uvScale[0], o.uvScale[1], o.uvOffset[0], o.uvOffset[1]);
}

bool ShadowBatcher::Init(ID3D11Device* device, ShaderLibrary& shaders)
{
    const ShaderPermutation* opaquePerm = shaders.Get(L"Engine/Shaders/ShadowDepth.hlsl");
    if (!opaquePerm)
    {
        SE_LOG_ERROR("ShadowBatcher: ShadowDepth.hlsl failed");
        return false;
    }
    const ShaderPermutation* cutoutPerm = shaders.Get(
        L"Engine/Shaders/ShadowDepth.hlsl", { { "SHADOW_ALPHA_TEST", "1" } });
    if (!cutoutPerm)
    {
        SE_LOG_ERROR("ShadowBatcher: ShadowDepth.hlsl (SHADOW_ALPHA_TEST=1) failed");
        return false;
    }

    SE_HR(device->CreateInputLayout(
        k_opaqueShadowInputLayout, static_cast<UINT>(std::size(k_opaqueShadowInputLayout)),
        opaquePerm->vsBlob->GetBufferPointer(), opaquePerm->vsBlob->GetBufferSize(),
        m_opaqueLayout.GetAddressOf()));

    SE_HR(device->CreateInputLayout(
        k_cutoutShadowInputLayout, static_cast<UINT>(std::size(k_cutoutShadowInputLayout)),
        cutoutPerm->vsBlob->GetBufferPointer(), cutoutPerm->vsBlob->GetBufferSize(),
        m_cutoutLayout.GetAddressOf()));

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.MaxLOD   = D3D11_FLOAT32_MAX;
    SE_HR(device->CreateSamplerState(&sd, m_alphaSampler.GetAddressOf()));

    if (!m_materialCB.Create(device))
        return false;

    std::vector<MeshVertex> verts;
    std::vector<uint32_t>   idx;
    BuildUnitSphere(1.0f, 16, 16, verts, idx);
    if (!m_sphereVB.Create(device, verts.data(), verts.size()))
        return false;
    if (!m_sphereIB.Create(device, idx.data(), static_cast<uint32_t>(idx.size())))
        return false;

    return true;
}

void ShadowBatcher::Shutdown()
{
    m_instanceVB.Reset();
    m_instanceCapacity = 0;
    m_instanceCursor   = 0;
    m_alphaSampler.Reset();
    m_cutoutLayout.Reset();
    m_opaqueLayout.Reset();
}

bool ShadowBatcher::UploadInstances(ID3D11DeviceContext* ctx, uint32_t& outBaseInstance)
{
    const uint32_t needed = static_cast<uint32_t>(m_instances.size());
    if (needed == 0)
    {
        outBaseInstance = 0;
        return true;
    }

    if (needed > m_instanceCapacity)
    {
        // Reserve room for several shadow passes so NO_OVERWRITE sub-allocation avoids stalls.
        uint32_t capacity = (std::max)(m_instanceCapacity, 1024u);
        while (capacity < needed * 2u)
            capacity *= 2;

        Microsoft::WRL::ComPtr<ID3D11Device> device;
        ctx->GetDevice(device.GetAddressOf());

        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth      = capacity * static_cast<uint32_t>(sizeof(XMFLOAT4X4));
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.BindFlags      = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        m_instanceVB.Reset();
        m_instanceCapacity = 0;
        m_instanceCursor   = 0;
        if (FAILED(device->CreateBuffer(&bd, nullptr, m_instanceVB.GetAddressOf())))
        {
            SE_LOG_ERROR("ShadowBatcher: instance VB (%u instances) creation failed", capacity);
            return false;
        }
        m_instanceCapacity = capacity;
    }

    const bool discard = (m_instanceCursor == 0 || m_instanceCursor + needed > m_instanceCapacity);
    if (discard)
        m_instanceCursor = 0;

    D3D11_MAPPED_SUBRESOURCE mapped = {};
    const D3D11_MAP mapType = discard ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE;
    if (FAILED(ctx->Map(m_instanceVB.Get(), 0, mapType, 0, &mapped)))
        return false;

    auto* dst = reinterpret_cast<XMFLOAT4X4*>(mapped.pData) + m_instanceCursor;
    std::memcpy(dst, m_instances.data(), needed * sizeof(XMFLOAT4X4));
    ctx->Unmap(m_instanceVB.Get(), 0);

    outBaseInstance = m_instanceCursor;
    m_instanceCursor += needed;
    return true;
}

uint32_t ShadowBatcher::DrawPass(ID3D11DeviceContext* ctx,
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

    uint32_t baseInstance = 0;
    if (!UploadInstances(ctx, baseInstance))
        return 0;

    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const UINT stride = sizeof(XMFLOAT4X4);
    const UINT offset = 0;
    ctx->IASetVertexBuffers(2, 1, m_instanceVB.GetAddressOf(), &stride, &offset);

    uint32_t draws = 0;

    // 1. Opaque pass: position-only 12 B/vert stream 0, PS = nullptr (2x hardware Z-only),
    //    CULL_BACK, no per-submesh CB updates or SRV binds.
    if (!m_opaqueGroups.empty() || sphereCount > 0)
    {
        ctx->IASetInputLayout(m_opaqueLayout.Get());
        ctx->RSSetState(cfg.opaqueRS);
        ctx->VSSetShader(cfg.opaqueVS, nullptr, 0);
        ctx->PSSetShader(cfg.opaquePS, nullptr, 0);

        for (const OpaqueGroup& group : m_opaqueGroups)
        {
            group.mesh->DrawSubMeshPositionOnlyInstanced(ctx, group.subMesh, group.count,
                                                         baseInstance + group.firstInstance);
            ++draws;
        }
        if (sphereCount > 0)
        {
            m_sphereVB.BindPositionOnly(ctx);
            m_sphereIB.Bind(ctx);
            ctx->DrawIndexedInstanced(m_sphereIB.GetCount(), sphereCount, 0, 0,
                                      baseInstance + sphereFirstInstance);
            ++draws;
        }
    }

    // 2. Cutout / billboard pass: slot 0 pos + slot 1 attrs (UV0..2), CULL_NONE, alpha-test PS
    //    bound only when alphaTest is true; cutout VS always bound so billboards read TexCoord2.
    if (!m_cutoutGroups.empty())
    {
        ctx->IASetInputLayout(m_cutoutLayout.Get());
        ctx->RSSetState(cfg.cutoutRS);
        ctx->VSSetShader(cfg.cutoutVS, nullptr, 0);
        ctx->PSSetSamplers(0, 1, m_alphaSampler.GetAddressOf());

        int boundAlphaTest = -1;
        ID3D11ShaderResourceView* boundAlbedo = nullptr;
        bool haveBoundMat = false;
        CutoutMaterialKey boundMat = {};

        for (const CutoutGroup& group : m_cutoutGroups)
        {
            const int wantAlphaTest = group.mat.alphaTest ? 1 : 0;
            if (wantAlphaTest != boundAlphaTest)
            {
                ctx->PSSetShader(group.mat.alphaTest ? cfg.cutoutPS : cfg.opaquePS, nullptr, 0);
                boundAlphaTest = wantAlphaTest;
            }
            if (!haveBoundMat || !(group.mat == boundMat))
            {
                ShadowMaterialCBData matCB = {};
                matCB.alphaCutoff = group.mat.alphaCutoff;
                matCB.billboard   = group.mat.billboard ? 1.0f : 0.0f;
                matCB.uvSet       = static_cast<float>(group.mat.uvSet);
                matCB.facing[0]   = cfg.facing.x;
                matCB.facing[1]   = cfg.facing.y;
                matCB.facing[2]   = cfg.facing.z;
                matCB.facing[3]   = cfg.facing.w;
                matCB.albedoST[0] = group.mat.uvScale[0];
                matCB.albedoST[1] = group.mat.uvScale[1];
                matCB.albedoST[2] = group.mat.uvOffset[0];
                matCB.albedoST[3] = group.mat.uvOffset[1];
                m_materialCB.Update(ctx, matCB);
                m_materialCB.BindVS(ctx, 1);
                if (group.mat.alphaTest)
                    m_materialCB.BindPS(ctx, 1);
                boundMat = group.mat;
                haveBoundMat = true;
            }
            if (group.mat.alphaTest && group.mat.albedo != boundAlbedo)
            {
                ctx->PSSetShaderResources(0, 1, &group.mat.albedo);
                boundAlbedo = group.mat.albedo;
            }
            group.mesh->DrawSubMeshInstanced(ctx, group.subMesh, group.count,
                                             baseInstance + group.firstInstance);
            ++draws;
        }
    }

    // Unbind slot-2 instance VB and PS t0 so subsequent passes see clean state.
    ID3D11Buffer* nullVB = nullptr;
    const UINT zero = 0;
    ctx->IASetVertexBuffers(2, 1, &nullVB, &zero, &zero);
    ID3D11ShaderResourceView* nullSRV = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSRV);

    return draws;
}

} // namespace SE
