#include "Engine/Renderer/LocalShadowAtlas.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Core/HResult.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace SE {

using namespace DirectX;

namespace {

// D3D11 TextureCube face look/up directions (left-handed coordinate system).
// Faces: 0=+X, 1=-X, 2=+Y, 3=-Y, 4=+Z, 5=-Z
constexpr XMFLOAT3 k_lookDirs[6] = {
    { +1,  0,  0 }, { -1,  0,  0 },
    {  0, +1,  0 }, {  0, -1,  0 },
    {  0,  0, +1 }, {  0,  0, -1 }
};
constexpr XMFLOAT3 k_upDirs[6] = {
    { 0, 1,  0 }, { 0, 1,  0 },
    { 0, 0, -1 }, { 0, 0, +1 },
    { 0, 1,  0 }, { 0, 1,  0 }
};

uint64_t FnvMix(uint64_t h, const void* data, size_t len)
{
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i)
    {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ull;
    }
    return h;
}

bool RectsOverlap(uint32_t ax, uint32_t ay, uint32_t as,
                  uint32_t bx, uint32_t by, uint32_t bs)
{
    return ax < bx + bs && bx < ax + as && ay < by + bs && by < ay + as;
}

} // namespace

XMMATRIX LocalShadowAtlas::FaceView(XMFLOAT3 pos, int face)
{
    XMVECTOR eye  = XMLoadFloat3(&pos);
    XMVECTOR look = XMLoadFloat3(&k_lookDirs[face]);
    XMVECTOR up   = XMLoadFloat3(&k_upDirs[face]);
    return XMMatrixLookToLH(eye, look, up);
}

bool LocalShadowAtlas::HasAnyCaster(const LightEnvironment& lights,
                                    const bool lightCastsShadow[8],
                                    const SpotLight* spotLights,
                                    int spotCount)
{
    for (int i = 0; i < spotCount; ++i)
        if (spotLights[i].enabled && spotLights[i].range > 0.1f)
            return true;
    for (int i = 0; i < lights.numLights && i < 8; ++i)
        if (lights.lights[i].enabled && lightCastsShadow[i] && lights.lights[i].radius > 0.05f)
            return true;
    return false;
}

bool LocalShadowAtlas::Init(Rhi::Device& device, ShaderLibrary& shaders, uint32_t resolution)
{
    m_resolution = resolution;

    m_opaquePerm = shaders.Get("Engine/Shaders/ShadowDepth.hlsl");
    if (!m_opaquePerm) { SE_LOG_ERROR("LocalShadowAtlas: ShadowDepth.hlsl failed"); return false; }
    m_cutoutPerm = shaders.Get("Engine/Shaders/ShadowDepth.hlsl", { { "SHADOW_ALPHA_TEST", "1" } });
    if (!m_cutoutPerm) { SE_LOG_ERROR("LocalShadowAtlas: ShadowDepth.hlsl (cutout) failed"); return false; }
    m_clearPerm = shaders.Get("Engine/Shaders/DepthClear.hlsl");
    if (!m_clearPerm) { SE_LOG_ERROR("LocalShadowAtlas: DepthClear.hlsl failed"); return false; }

    // Single D32_FLOAT depth atlas (Reversed-Z gives uniform precision down to nearZ=0.1 m).
    D3D11_TEXTURE2D_DESC td = {};
    td.Width      = resolution;
    td.Height     = resolution;
    td.MipLevels  = 1;
    td.ArraySize  = 1;
    td.Format     = DXGI_FORMAT_R32_TYPELESS;
    td.SampleDesc = { 1, 0 };
    td.Usage      = D3D11_USAGE_DEFAULT;
    td.BindFlags  = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    SE_HR(D3D11(device)->CreateTexture2D(&td, nullptr, m_atlasTex.GetAddressOf()));

    D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
    dsvDesc.Format        = DXGI_FORMAT_D32_FLOAT;
    dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    SE_HR(D3D11(device)->CreateDepthStencilView(m_atlasTex.Get(), &dsvDesc, m_dsv.GetAddressOf()));

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format              = DXGI_FORMAT_R32_FLOAT;
    srvDesc.ViewDimension       = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;
    SE_HR(D3D11(device)->CreateShaderResourceView(m_atlasTex.Get(), &srvDesc, m_atlasSRV.GetAddressOf()));

    // Reversed-Z hardware PCF comparison sampler: near=1, far=0 -> receiver lit iff dref >= stored.
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter         = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
    sd.ComparisonFunc = D3D11_COMPARISON_GREATER_EQUAL;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
    sd.BorderColor[0] = sd.BorderColor[1] = sd.BorderColor[2] = sd.BorderColor[3] = 0.0f;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    SE_HR(D3D11(device)->CreateSamplerState(&sd, m_cmpSampler.GetAddressOf()));

    // Reversed-Z rasterizers: negative SlopeScaledDepthBias pushes caster depth toward 0 (far).
    D3D11_RASTERIZER_DESC rs = {};
    rs.FillMode             = D3D11_FILL_SOLID;
    rs.CullMode             = D3D11_CULL_BACK;
    rs.DepthBias            = 0;
    rs.SlopeScaledDepthBias = -1.5f;
    rs.DepthClipEnable      = TRUE;
    SE_HR(D3D11(device)->CreateRasterizerState(&rs, m_opaqueRS.GetAddressOf()));

    rs.CullMode = D3D11_CULL_NONE;
    SE_HR(D3D11(device)->CreateRasterizerState(&rs, m_cutoutRS.GetAddressOf()));

    D3D11_RASTERIZER_DESC clearRs = {};
    clearRs.FillMode        = D3D11_FILL_SOLID;
    clearRs.CullMode        = D3D11_CULL_NONE;
    clearRs.DepthClipEnable = FALSE;
    SE_HR(D3D11(device)->CreateRasterizerState(&clearRs, m_clearRS.GetAddressOf()));

    D3D11_DEPTH_STENCIL_DESC ds = {};
    ds.DepthEnable    = TRUE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds.DepthFunc      = D3D11_COMPARISON_GREATER_EQUAL;
    SE_HR(D3D11(device)->CreateDepthStencilState(&ds, m_reversedZDS.GetAddressOf()));

    ds.DepthFunc = D3D11_COMPARISON_ALWAYS;
    SE_HR(D3D11(device)->CreateDepthStencilState(&ds, m_clearDS.GetAddressOf()));

    // Dynamic StructuredBuffer for up to k_maxTiles tile descriptors (t6).
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth           = k_maxTiles * sizeof(TileGPU);
    bd.Usage               = D3D11_USAGE_DYNAMIC;
    bd.BindFlags           = D3D11_BIND_SHADER_RESOURCE;
    bd.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
    bd.MiscFlags           = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    bd.StructureByteStride = sizeof(TileGPU);
    SE_HR(D3D11(device)->CreateBuffer(&bd, nullptr, m_tileBuffer.GetAddressOf()));

    D3D11_SHADER_RESOURCE_VIEW_DESC bufSrv = {};
    bufSrv.Format              = DXGI_FORMAT_UNKNOWN;
    bufSrv.ViewDimension       = D3D11_SRV_DIMENSION_BUFFER;
    bufSrv.Buffer.FirstElement = 0;
    bufSrv.Buffer.NumElements  = k_maxTiles;
    SE_HR(D3D11(device)->CreateShaderResourceView(m_tileBuffer.Get(), &bufSrv, m_tileSRV.GetAddressOf()));

    if (!m_cb.Create(device)) return false;

    InvalidateCache();
    SE_LOG_INFO("LocalShadowAtlas: initialised %ux%u D32_FLOAT Reversed-Z atlas", resolution, resolution);
    return true;
}

void LocalShadowAtlas::Shutdown()
{
    m_cache.clear();
    m_tileSRV.Reset();
    m_tileBuffer.Reset();
    m_clearDS.Reset();
    m_reversedZDS.Reset();
    m_clearRS.Reset();
    m_cutoutRS.Reset();
    m_opaqueRS.Reset();
    m_cmpSampler.Reset();
    m_atlasSRV.Reset();
    m_dsv.Reset();
    m_atlasTex.Reset();
    m_opaquePerm = nullptr;
    m_cutoutPerm = nullptr;
    m_clearPerm  = nullptr;
}

void LocalShadowAtlas::InvalidateCache()
{
    m_cache.clear();
}

void LocalShadowAtlas::ResetFrameState()
{
    for (int i = 0; i < 8 * 6; ++i)
        m_pointShadowTiles[i] = -1;
    for (int i = 0; i < SpotLight::k_maxSpotLights; ++i)
    {
        m_spotShadowTiles[i] = -1;
        m_spotTileUVRects[i] = { 0.0f, 0.0f, 0.0f, 0.0f };
        m_spotViewProjs[i]   = XMMatrixIdentity();
    }
    m_lastRenderedTiles = 0;
    m_lastCachedTiles   = 0;
}

void LocalShadowAtlas::ClearTileDepth(ID3D11DeviceContext* ctx, uint32_t x, uint32_t y, uint32_t size)
{
    D3D11_VIEWPORT vp = {};
    vp.TopLeftX = static_cast<float>(x);
    vp.TopLeftY = static_cast<float>(y);
    vp.Width    = static_cast<float>(size);
    vp.Height   = static_cast<float>(size);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(m_clearRS.Get());
    ctx->OMSetDepthStencilState(m_clearDS.Get(), 0);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(m_clearPerm->vs.Get(), nullptr, 0);
    ctx->PSSetShader(nullptr, nullptr, 0);
    ctx->Draw(3, 0);
}

bool LocalShadowAtlas::IsTileCachedAndClean(uint32_t x, uint32_t y, uint32_t size,
                                            uint64_t lightHash, uint64_t staticHash,
                                            bool hasDynamic)
{
    if (hasDynamic)
        return false;
    for (const CachedTile& entry : m_cache)
    {
        if (entry.valid && entry.x == x && entry.y == y && entry.size == size)
            return entry.lightHash == lightHash &&
                   entry.staticHash == staticHash &&
                   !entry.hadDynamic;
    }
    return false;
}

void LocalShadowAtlas::InvalidateOverlappingCache(uint32_t x, uint32_t y, uint32_t size)
{
    m_cache.erase(
        std::remove_if(m_cache.begin(), m_cache.end(),
            [&](const CachedTile& e) {
                return RectsOverlap(e.x, e.y, e.size, x, y, size);
            }),
        m_cache.end());
}

void LocalShadowAtlas::RecordTileCache(uint32_t x, uint32_t y, uint32_t size,
                                       uint64_t lightHash, uint64_t staticHash,
                                       bool hasDynamic)
{
    InvalidateOverlappingCache(x, y, size);
    m_cache.push_back({ x, y, size, lightHash, staticHash, hasDynamic, true });
}

uint32_t LocalShadowAtlas::Render(ID3D11DeviceContext* ctx,
                                  ShadowBatcher& batcher,
                                  const ShadowCasterList& casters,
                                  const LightEnvironment& lights,
                                  const bool lightCastsShadow[8],
                                  float pointShadowBias,
                                  const SpotLight* spotLights,
                                  int spotCount,
                                  const Frustum* cameraFrustum,
                                  XMFLOAT3 cameraPos)
{
    ResetFrameState();

    const float invAtlas = 1.0f / static_cast<float>(m_resolution);
    const uint32_t halfRes = m_resolution / 2;

    // World-space AABB of a 5-point perspective pyramid (apex + 4 far corners).
    auto frustumPyramidAABB = [](XMMATRIX view, float halfTan, float farDist) -> AABB {
        const XMMATRIX invView = XMMatrixInverse(nullptr, view);
        const float e = halfTan * farDist;
        const XMFLOAT3 localPts[5] = {
            { 0.0f, 0.0f, 0.0f },
            { -e, -e, farDist }, {  e, -e, farDist },
            {  e,  e, farDist }, { -e,  e, farDist },
        };
        AABB box;
        for (const XMFLOAT3& p : localPts)
        {
            XMFLOAT3 wp;
            XMStoreFloat3(&wp, XMVector3TransformCoord(XMLoadFloat3(&p), invView));
            box.Expand(wp);
        }
        return box;
    };

    // Collect enabled, camera-visible shadow-casting point lights sorted by priority.
    struct PointCandidate
    {
        int   index;
        float priority;
    };
    std::vector<PointCandidate> pointCandidates;
    const XMVECTOR camPosV = XMLoadFloat3(&cameraPos);
    for (int i = 0; i < lights.numLights && i < 8; ++i)
    {
        const auto& l = lights.lights[i];
        if (!l.enabled || !lightCastsShadow[i] || l.radius <= 0.05f)
            continue;
        if (cameraFrustum)
        {
            AABB sphereBox;
            sphereBox.min = { l.position.x - l.radius, l.position.y - l.radius, l.position.z - l.radius };
            sphereBox.max = { l.position.x + l.radius, l.position.y + l.radius, l.position.z + l.radius };
            if (!cameraFrustum->TestAABB(sphereBox))
                continue;
        }
        const float dist = XMVectorGetX(XMVector3Length(XMVectorSubtract(XMLoadFloat3(&l.position), camPosV)));
        pointCandidates.push_back({ i, l.radius / (std::max)(dist, 1.0f) });
    }
    std::sort(pointCandidates.begin(), pointCandidates.end(),
        [](const PointCandidate& a, const PointCandidate& b) {
            if (a.priority != b.priority) return a.priority > b.priority;
            return a.index < b.index;
        });

    // Build tile render plan.
    struct PlannedTile
    {
        uint32_t  x = 0, y = 0, size = 0;
        XMMATRIX  viewProj = XMMatrixIdentity();
        XMFLOAT3  lightPos = {};
        float     normalBiasPerDist = 0.0f;
        float     depthBias = 0.0f;
        uint64_t  lightHash = 0;
    };
    std::vector<PlannedTile> plan;
    plan.reserve(k_maxTiles);

    // Quadrant 0: reserved for camera-visible spot lights (1x 1024^2, up to 4x 512^2, or up to 8x 256^2).
    struct SpotPlan
    {
        int      spotIdx;
        XMMATRIX viewProj;
        float    halfTan;
    };
    std::vector<SpotPlan> activeSpots;
    for (int i = 0; i < spotCount && static_cast<int>(activeSpots.size()) < SpotLight::k_maxSpotLights; ++i)
    {
        const SpotLight& sl = spotLights[i];
        if (!sl.enabled || sl.range <= 0.1f)
            continue;
        const XMVECTOR pos = XMLoadFloat3(&sl.position);
        const XMVECTOR dir = XMVector3Normalize(XMLoadFloat3(&sl.direction));
        XMVECTOR up = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
        if (fabsf(XMVectorGetY(dir)) > 0.99f)
            up = XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
        const XMMATRIX view = XMMatrixLookToLH(pos, dir, up);
        const float fovRad  = XMConvertToRadians((std::clamp)(sl.outerAngle * 2.0f, 2.0f, 170.0f));
        const float halfTan = tanf(fovRad * 0.5f);
        if (cameraFrustum && !cameraFrustum->TestAABB(frustumPyramidAABB(view, halfTan, sl.range)))
            continue;
        const float nearZ   = (std::max)(0.1f, sl.range * 0.005f);
        const XMMATRIX proj = XMMatrixPerspectiveFovLH(fovRad, 1.0f, sl.range, nearZ);
        activeSpots.push_back({ i, XMMatrixMultiply(view, proj), halfTan });
    }

    uint32_t firstPointQuadrant = activeSpots.empty() ? 0u : 1u;
    if (!activeSpots.empty())
    {
        const uint32_t gridSide = (activeSpots.size() == 1) ? 1u
                                : (activeSpots.size() <= 4) ? 2u : 4u;
        const uint32_t tileSize = halfRes / gridSide;

        for (size_t k = 0; k < activeSpots.size(); ++k)
        {
            const int spotIdx   = activeSpots[k].spotIdx;
            const SpotLight& sl = spotLights[spotIdx];
            const uint32_t tx   = static_cast<uint32_t>(k % gridSide) * tileSize;
            const uint32_t ty   = static_cast<uint32_t>(k / gridSide) * tileSize;
            m_spotViewProjs[spotIdx] = activeSpots[k].viewProj;

            uint64_t h = 14695981039346656037ull;
            const uint32_t kind = 1;
            h = FnvMix(h, &kind, sizeof(kind));
            h = FnvMix(h, &sl.position, sizeof(sl.position));
            h = FnvMix(h, &sl.direction, sizeof(sl.direction));
            h = FnvMix(h, &sl.range, sizeof(sl.range));
            h = FnvMix(h, &sl.outerAngle, sizeof(sl.outerAngle));

            PlannedTile t;
            t.x = tx; t.y = ty; t.size = tileSize;
            t.viewProj          = activeSpots[k].viewProj;
            t.lightPos          = sl.position;
            t.normalBiasPerDist = (2.0f * activeSpots[k].halfTan) / static_cast<float>(tileSize);
            // Depth-proportional Reversed-Z bias (dref = ndc.z * (1 + k)) scales as O(d), not O(d^2/near).
            t.depthBias         = (std::max)(sl.shadowBias * 4.0f, 0.001f);
            t.lightHash         = h;
            m_spotShadowTiles[spotIdx] = static_cast<int>(plan.size());
            m_spotTileUVRects[spotIdx] = { tx * invAtlas, ty * invAtlas, tileSize * invAtlas, tileSize * invAtlas };
            plan.push_back(t);
        }
    }

    // Remaining quadrants: point light faces, culled per face against the camera frustum.
    // Slightly widened face FOV (2 * atan(1.02)) eliminates cube-edge seams under normal-offset + PCF.
    if (!pointCandidates.empty())
    {
        constexpr float k_faceHalfTan = 1.02f;
        const float faceFovRad = 2.0f * atanf(k_faceHalfTan);

        struct FacePlan
        {
            int      lightIdx;
            int      face;
            XMMATRIX viewProj;
        };
        std::vector<FacePlan> visibleFaces;
        visibleFaces.reserve(pointCandidates.size() * 6);
        for (const PointCandidate& cand : pointCandidates)
        {
            const auto& light = lights.lights[cand.index];
            const float nearZ = (std::max)(0.1f, light.radius * 0.005f);
            const XMMATRIX proj = XMMatrixPerspectiveFovLH(faceFovRad, 1.0f, light.radius, nearZ);
            for (int face = 0; face < 6; ++face)
            {
                const XMMATRIX view = FaceView(light.position, face);
                if (cameraFrustum &&
                    !cameraFrustum->TestAABB(frustumPyramidAABB(view, k_faceHalfTan, light.radius)))
                    continue;
                visibleFaces.push_back({ cand.index, face, XMMatrixMultiply(view, proj) });
            }
        }

        if (!visibleFaces.empty())
        {
            const uint32_t availQuads   = 4u - firstPointQuadrant;
            const bool use512           = (visibleFaces.size() <= availQuads * 4u);
            const uint32_t faceSize     = use512 ? (halfRes / 2u) : (halfRes / 4u);
            const uint32_t perQuadSide  = halfRes / faceSize;
            const uint32_t perQuadTiles = perQuadSide * perQuadSide;
            const uint32_t maxFaceSlots = availQuads * perQuadTiles;

            uint32_t slotIndex = 0;
            for (const FacePlan& fp : visibleFaces)
            {
                if (slotIndex >= maxFaceSlots || plan.size() >= k_maxTiles)
                    break;
                const auto& light    = lights.lights[fp.lightIdx];
                const uint32_t quad  = firstPointQuadrant + (slotIndex / perQuadTiles);
                const uint32_t local = slotIndex % perQuadTiles;
                const uint32_t qx    = (quad & 1u) * halfRes;
                const uint32_t qy    = (quad >> 1u) * halfRes;
                const uint32_t tx    = qx + (local % perQuadSide) * faceSize;
                const uint32_t ty    = qy + (local / perQuadSide) * faceSize;
                ++slotIndex;

                uint64_t h = 14695981039346656037ull;
                const uint32_t kind = 2u + static_cast<uint32_t>(fp.face);
                h = FnvMix(h, &kind, sizeof(kind));
                h = FnvMix(h, &light.position, sizeof(light.position));
                h = FnvMix(h, &light.radius, sizeof(light.radius));

                PlannedTile t;
                t.x = tx; t.y = ty; t.size = faceSize;
                t.viewProj          = fp.viewProj;
                t.lightPos          = light.position;
                t.normalBiasPerDist = (2.0f * k_faceHalfTan) / static_cast<float>(faceSize);
                t.depthBias         = (std::max)(pointShadowBias * 0.15f, 0.001f);
                t.lightHash         = h;
                m_pointShadowTiles[fp.lightIdx * 6 + fp.face] = static_cast<int>(plan.size());
                plan.push_back(t);
            }
        }
    }

    if (plan.empty())
        return 0;

    // Populate GPU tile metadata array.
    for (size_t i = 0; i < plan.size(); ++i)
    {
        const PlannedTile& t = plan[i];
        TileGPU& gpu = m_tilesCPU[i];
        XMStoreFloat4x4(&gpu.viewProj, t.viewProj);
        const float u0 = t.x * invAtlas;
        const float v0 = t.y * invAtlas;
        const float us = t.size * invAtlas;
        const float vs = t.size * invAtlas;
        const float pad = 1.5f * invAtlas; // keep PCF taps strictly inside this tile
        gpu.uvRect     = { u0, v0, us, vs };
        gpu.clampedUv  = { u0 + pad, v0 + pad, u0 + us - pad, v0 + vs - pad };
        gpu.biasParams = { t.normalBiasPerDist, t.depthBias, invAtlas, static_cast<float>(t.size) };
    }

    // Upload tile buffer once.
    {
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (SUCCEEDED(ctx->Map(m_tileBuffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        {
            std::memcpy(mapped.pData, m_tilesCPU, plan.size() * sizeof(TileGPU));
            ctx->Unmap(m_tileBuffer.Get(), 0);
        }
    }

    // Determine which tiles need re-rendering vs staying cached.
    const uint64_t staticHash = casters.StaticHash();
    std::vector<uint8_t> tileDirty(plan.size(), 0);
    std::vector<uint8_t> tileHasDyn(plan.size(), 0);
    std::vector<Frustum> tileFrustums(plan.size());
    bool anyDirty = false;
    for (size_t i = 0; i < plan.size(); ++i)
    {
        tileFrustums[i].ExtractFromVP(plan[i].viewProj);
        const bool hasDyn = casters.HasDynamicInFrustum(tileFrustums[i]);
        tileHasDyn[i] = hasDyn ? 1 : 0;
        if (IsTileCachedAndClean(plan[i].x, plan[i].y, plan[i].size,
                                 plan[i].lightHash, staticHash, hasDyn))
        {
            ++m_lastCachedTiles;
        }
        else
        {
            tileDirty[i] = 1;
            anyDirty = true;
        }
    }

    if (!anyDirty)
        return 0;

    // Unbind SRVs t5/t6 before binding atlas DSV (zero SRV/DSV hazards).
    Unbind(ctx);

    // Save pipeline state once across all dirty tiles.
    D3D11_VIEWPORT savedVP = {};
    UINT numVPs = 1;
    ID3D11RenderTargetView*  savedRTV = nullptr;
    ID3D11DepthStencilView*  savedDSV = nullptr;
    ID3D11RasterizerState*   savedRS  = nullptr;
    ID3D11DepthStencilState* savedDS  = nullptr;
    UINT savedStencilRef = 0;
    ctx->RSGetViewports(&numVPs, &savedVP);
    ctx->OMGetRenderTargets(1, &savedRTV, &savedDSV);
    ctx->RSGetState(&savedRS);
    ctx->OMGetDepthStencilState(&savedDS, &savedStencilRef);

    ID3D11RenderTargetView* nullRTV = nullptr;
    ctx->OMSetRenderTargets(1, &nullRTV, m_dsv.Get());

    uint32_t draws = 0;
    for (size_t i = 0; i < plan.size(); ++i)
    {
        if (!tileDirty[i])
            continue;
        const PlannedTile& t = plan[i];
        ClearTileDepth(ctx, t.x, t.y, t.size);

        D3D11_VIEWPORT vp = {};
        vp.TopLeftX = static_cast<float>(t.x);
        vp.TopLeftY = static_cast<float>(t.y);
        vp.Width    = static_cast<float>(t.size);
        vp.Height   = static_cast<float>(t.size);
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetDepthStencilState(m_reversedZDS.Get(), 0);

        ShadowCBData cb;
        XMStoreFloat4x4(&cb.viewProj, t.viewProj);
        m_cb.Update(ctx, cb);
        m_cb.BindVS(ctx, 0);

        ShadowPassConfig cfg;
        cfg.opaqueVS = m_opaquePerm->vs.Get();
        cfg.opaquePS = nullptr; // 2x hardware Z-only fast path!
        cfg.cutoutVS = m_cutoutPerm->vs.Get();
        cfg.cutoutPS = m_cutoutPerm->ps.Get();
        cfg.opaqueRS = m_opaqueRS.Get();
        cfg.cutoutRS = m_cutoutRS.Get();
        cfg.facing   = { t.lightPos.x, t.lightPos.y, t.lightPos.z, 1.0f };
        draws += batcher.DrawPass(ctx, casters, tileFrustums[i], cfg);

        RecordTileCache(t.x, t.y, t.size, t.lightHash, staticHash, tileHasDyn[i] != 0);
        ++m_lastRenderedTiles;
    }

    // Restore pipeline state.
    ctx->OMSetRenderTargets(1, &savedRTV, savedDSV);
    ctx->RSSetViewports(1, &savedVP);
    ctx->RSSetState(savedRS);
    ctx->OMSetDepthStencilState(savedDS, savedStencilRef);
    if (savedRTV) savedRTV->Release();
    if (savedDSV) savedDSV->Release();
    if (savedRS)  savedRS->Release();
    if (savedDS)  savedDS->Release();

    return draws;
}

void LocalShadowAtlas::BindForLitPass(ID3D11DeviceContext* ctx)
{
    ID3D11ShaderResourceView* srvs[2] = { m_atlasSRV.Get(), m_tileSRV.Get() };
    ctx->PSSetShaderResources(5, 2, srvs);
    ctx->PSSetSamplers(2, 1, m_cmpSampler.GetAddressOf());
}

void LocalShadowAtlas::Unbind(ID3D11DeviceContext* ctx)
{
    ID3D11ShaderResourceView* nullSRVs[2] = { nullptr, nullptr };
    ctx->PSSetShaderResources(5, 2, nullSRVs);
}

} // namespace SE
