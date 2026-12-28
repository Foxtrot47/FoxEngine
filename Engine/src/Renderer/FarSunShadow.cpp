#include "Engine/Renderer/FarSunShadow.h"
#include "Engine/Core/Logger.h"
#include <algorithm>
#include <cmath>

namespace SE {

using namespace DirectX;

namespace {

constexpr uint32_t k_nearResolution = 2048;
constexpr uint32_t k_nearTiles = 2; // per side
constexpr uint32_t k_wideTiles = 4;
constexpr float    k_redrawAngle = 0.02f * XM_PI / 180.0f; // light movement that dates a map
constexpr float    k_nearDrift = 0.2f; // of the near map's half size, camera movement
constexpr float    k_depthPad = 2.0f;

XMMATRIX BoxProjection(const XMFLOAT3& lo, const XMFLOAT3& hi)
{
    return XMMatrixOrthographicOffCenterLH(lo.x, hi.x, lo.y, hi.y, lo.z, hi.z);
}

// Bounds of the level casters in light space, tighter than the transformed world bounds.
AABB LevelLightBounds(const ShadowCasterList& casters, FXMMATRIX basis)
{
    AABB box;
    const auto expand = [&](const AABB& bounds) {
        const AABB inLight = Frustum::TransformAABB(bounds, basis);
        box.Expand(inLight.min);
        box.Expand(inLight.max);
    };
    for (const ShadowCaster& caster : casters.Meshes())
        if (caster.isLevel && caster.worldBounds.IsValid())
            expand(caster.worldBounds);
    for (const ShadowSphereCaster& sphere : casters.Spheres())
        if (sphere.isStatic)
            expand(sphere.Bounds());
    return box;
}

} // namespace

bool FarSunShadow::Init(ID3D11Device* device, ShaderLibrary& shaders)
{
    m_device = device;
    m_opaquePerm = shaders.Get(L"Engine/Shaders/ShadowDepth.hlsl");
    m_cutoutPerm = shaders.Get(L"Engine/Shaders/ShadowDepth.hlsl", { { "SHADOW_ALPHA_TEST", "1" } });
    if (!m_opaquePerm || !m_cutoutPerm)
    {
        SE_LOG_ERROR("FarSunShadow: ShadowDepth.hlsl failed");
        return false;
    }
    // The cascades' states (CascadedShadowMap::Init).
    D3D11_RASTERIZER_DESC rs = {};
    rs.FillMode = D3D11_FILL_SOLID;
    rs.CullMode = D3D11_CULL_BACK;
    rs.SlopeScaledDepthBias = 1.25f;
    rs.DepthClipEnable = FALSE;
    SE_HR(device->CreateRasterizerState(&rs, &m_opaqueRS));
    rs.CullMode = D3D11_CULL_NONE;
    SE_HR(device->CreateRasterizerState(&rs, &m_cutoutRS));
    return m_shadowCB.Create(device) && m_cb.Create(device);
}

void FarSunShadow::Reset()
{
    for (Map& map : m_maps)
        map = {};
    m_dirty = true;
}

bool FarSunShadow::CreateMap(Map& map, uint32_t resolution, uint32_t tilesPerSide)
{
    map = {};
    m_dirty = true;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = td.Height = resolution;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16_TYPELESS;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv = {};
    dsv.Format = DXGI_FORMAT_D16_UNORM;
    dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    D3D11_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.Format = DXGI_FORMAT_R16_UNORM;
    srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv.Texture2D.MipLevels = 1;
    for (int i = 0; i < 2; ++i)
    {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        HRESULT hr = m_device->CreateTexture2D(&td, nullptr, &texture);
        if (SUCCEEDED(hr)) hr = m_device->CreateDepthStencilView(texture.Get(), &dsv, &map.dsv[i]);
        if (SUCCEEDED(hr)) hr = m_device->CreateShaderResourceView(texture.Get(), &srv, &map.srv[i]);
        if (FAILED(hr))
        {
            SE_LOG_ERROR("FarSunShadow: %ux%u map failed: 0x%08X", resolution, resolution, hr);
            map = {};
            return false;
        }
    }
    map.resolution = resolution;
    map.tilesPerSide = tilesPerSide;
    return true;
}

// Resolutions follow the level's size, not the light: the maps are not recreated as the sun moves.
bool FarSunShadow::ResizeMaps(const AABB& levelBounds, float texelSize, uint32_t maxResolution)
{
    const XMFLOAT3& lo = levelBounds.min;
    const XMFLOAT3& hi = levelBounds.max;
    const float dx = hi.x - lo.x, dy = hi.y - lo.y, dz = hi.z - lo.z;
    const float diagonal = std::sqrt(dx * dx + dy * dy + dz * dz);
    const float wanted = (std::min)(std::ceil(diagonal / texelSize / 256.0f) * 256.0f, static_cast<float>(maxResolution));
    const uint32_t wideResolution = (std::max)(static_cast<uint32_t>(wanted), 256u);
    // A wide map that already reaches the texel size needs no near one.
    const bool wantNear = diagonal > texelSize * static_cast<float>(wideResolution) * 1.01f;

    Map& wide = m_maps[Wide];
    Map& nearMap = m_maps[Near];
    if (wide.resolution != wideResolution && !CreateMap(wide, wideResolution, k_wideTiles))
        return false;
    if (wantNear && nearMap.resolution == 0)
        CreateMap(nearMap, k_nearResolution, k_nearTiles);
    else if (!wantNear && nearMap.resolution != 0)
    {
        nearMap = {};
        m_dirty = true;
    }
    return true;
}

bool FarSunShadow::IsDue(MapIndex index, const View& level, FXMVECTOR eye, float nearHalf) const
{
    const Map&  map  = m_maps[index];
    const View& view = map.active;
    if (!map.valid || view.casterHash != level.casterHash)
        return true;
    const XMVECTOR turned = XMVectorSubtract(XMLoadFloat3(&level.toLight), XMLoadFloat3(&view.toLight));
    if (XMVectorGetX(XMVector3Length(turned)) > k_redrawAngle)
        return true;
    if (index == Wide)
        return false;

    const float half = 0.5f * (view.boxMax.x - view.boxMin.x);
    XMFLOAT3 now;
    XMStoreFloat3(&now, XMVector3TransformCoord(eye, XMLoadFloat4x4(&view.basis)));
    const float driftX = std::fabs(now.x - 0.5f * (view.boxMin.x + view.boxMax.x));
    const float driftY = std::fabs(now.y - 0.5f * (view.boxMin.y + view.boxMax.y));
    return std::fabs(half - nearHalf) > 0.01f * nearHalf || (std::max)(driftX, driftY) > k_nearDrift * half;
}

void FarSunShadow::StartRedraw(MapIndex index, const View& level, FXMVECTOR eye, float nearHalf)
{
    Map&  map  = m_maps[index];
    View& view = map.pending;
    view = level;
    if (index == Near)
    {
        XMFLOAT3 centre;
        XMStoreFloat3(&centre, XMVector3TransformCoord(eye, XMLoadFloat4x4(&view.basis)));
        view.boxMin.x = centre.x - nearHalf;
        view.boxMax.x = centre.x + nearHalf;
        view.boxMin.y = centre.y - nearHalf;
        view.boxMax.y = centre.y + nearHalf;
    }
    // The wide box is not square: a low sun foreshortens the ground along light-space y,
    // so filling the texture both ways keeps texels square on the ground.
    view.texelWorld = (std::max)(view.boxMax.x - view.boxMin.x, view.boxMax.y - view.boxMin.y) /
                      static_cast<float>(map.resolution);
    map.drawing = true;
    map.nextTile = 0;
}

// Returns whether any map has tiles left to draw.
bool FarSunShadow::StartDueRedraws(const View& level, FXMVECTOR eye, float texelSize)
{
    const float nearHalf = 0.5f * k_nearResolution * texelSize;
    bool drawing = false;
    for (MapIndex index : { Near, Wide })
    {
        const Map& map = m_maps[index];
        if (map.resolution == 0)
            continue;
        if (!map.drawing && IsDue(index, level, eye, nearHalf))
            StartRedraw(index, level, eye, nearHalf);
        drawing |= map.drawing;
    }
    return drawing;
}

// One tile, or all of them while the map has nothing to show; swaps the map in once complete.
uint32_t FarSunShadow::DrawDueTiles(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                                    const ShadowCasterList& casters, Map& map)
{
    const uint32_t tileCount = map.tilesPerSide * map.tilesPerSide;
    uint32_t draws = 0;
    do
        draws += DrawTile(ctx, batcher, casters, map);
    while (!map.valid && map.nextTile < tileCount);
    if (map.nextTile == tileCount)
    {
        map.drawing = false;
        map.front ^= 1;
        map.valid = true;
        map.active = map.pending;
        m_dirty = true;
    }
    return draws;
}

uint32_t FarSunShadow::Update(ID3D11DeviceContext* ctx, ShadowBatcher& batcher, const ShadowCasterList& casters,
                              XMFLOAT3 toLight, XMFLOAT3 eye, float texelSize, uint32_t maxResolution)
{
    if (!casters.LevelBounds().IsValid())
    {
        if (IsActive())
            Reset();
        return 0;
    }
    if (!ResizeMaps(casters.LevelBounds(), texelSize, maxResolution))
        return 0;

    const XMVECTOR light = XMVector3Normalize(XMLoadFloat3(&toLight));
    const XMMATRIX basis = ShadowLightBasis(light);
    const AABB     box   = LevelLightBounds(casters, basis);
    View level;
    XMStoreFloat4x4(&level.basis, basis);
    XMStoreFloat3(&level.toLight, light);
    level.casterHash = casters.LevelHash();
    level.boxMin = { box.min.x, box.min.y, box.min.z - k_depthPad };
    level.boxMax = { box.max.x, box.max.y, box.max.z + k_depthPad };

    if (!StartDueRedraws(level, XMLoadFloat3(&eye), texelSize))
        return 0;

    UINT viewports = 1;
    D3D11_VIEWPORT savedVP = {};
    ComPtr<ID3D11RenderTargetView> savedRTV;
    ComPtr<ID3D11DepthStencilView> savedDSV;
    ComPtr<ID3D11RasterizerState>  savedRS;
    ctx->RSGetViewports(&viewports, &savedVP);
    ctx->OMGetRenderTargets(1, &savedRTV, &savedDSV);
    ctx->RSGetState(&savedRS);
    uint32_t draws = 0;
    for (Map& map : m_maps)
        if (map.drawing)
            draws += DrawDueTiles(ctx, batcher, casters, map);
    ctx->OMSetRenderTargets(1, savedRTV.GetAddressOf(), savedDSV.Get());
    ctx->RSSetViewports(1, &savedVP);
    ctx->RSSetState(savedRS.Get());
    return draws;
}

uint32_t FarSunShadow::DrawTile(ID3D11DeviceContext* ctx, ShadowBatcher& batcher, const ShadowCasterList& casters,
                                Map& map)
{
    const View& view = map.pending;
    ID3D11DepthStencilView* dsv = map.dsv[map.front ^ 1].Get();
    ID3D11RenderTargetView* nullRTV = nullptr;
    ctx->OMSetRenderTargets(1, &nullRTV, dsv);
    if (map.nextTile == 0)
        ctx->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);

    // A tile is its own sub-box of the light volume drawn to its own viewport.
    const uint32_t column = map.nextTile % map.tilesPerSide, row = map.nextTile / map.tilesPerSide;
    ++map.nextTile;
    const float sizeX = (view.boxMax.x - view.boxMin.x) / static_cast<float>(map.tilesPerSide);
    const float sizeY = (view.boxMax.y - view.boxMin.y) / static_cast<float>(map.tilesPerSide);
    const XMFLOAT3 lo = { view.boxMin.x + column * sizeX, view.boxMax.y - (row + 1) * sizeY, view.boxMin.z };
    const XMFLOAT3 hi = { lo.x + sizeX, lo.y + sizeY, view.boxMax.z };
    const XMMATRIX viewProj = XMLoadFloat4x4(&view.basis) * BoxProjection(lo, hi);

    const float side = static_cast<float>(map.resolution / map.tilesPerSide);
    const D3D11_VIEWPORT viewport = { column * side, row * side, side, side, 0.0f, 1.0f };
    ctx->RSSetViewports(1, &viewport);

    ShadowCBData cb;
    XMStoreFloat4x4(&cb.viewProj, viewProj);
    m_shadowCB.Update(ctx, cb);
    m_shadowCB.BindVS(ctx, 0);

    ShadowPassConfig cfg;
    cfg.opaqueVS = m_opaquePerm->vs.Get();
    cfg.cutoutVS = m_cutoutPerm->vs.Get();
    cfg.cutoutPS = m_cutoutPerm->ps.Get();
    cfg.opaqueRS = m_opaqueRS.Get();
    cfg.cutoutRS = m_cutoutRS.Get();
    cfg.facing = { view.toLight.x, view.toLight.y, view.toLight.z, 0.0f };
    cfg.minCasterSize = 1.5f * view.texelWorld;
    cfg.skipNearPlane = true;
    cfg.casterSet = ShadowCasterSet::Level;
    Frustum frustum;
    frustum.ExtractFromVP(viewProj);
    return batcher.DrawPass(ctx, casters, frustum, cfg);
}

void FarSunShadow::Bind(ID3D11DeviceContext* ctx, UINT texSlot, UINT cbSlot)
{
    if (m_dirty)
    {
        FarSunShadowCBData data = {};
        for (int i = 0; i < MapCount; ++i)
        {
            const Map& map = m_maps[i];
            if (!map.valid)
                continue;
            const View& view = map.active;
            XMStoreFloat4x4(&data.viewProj[i], XMLoadFloat4x4(&view.basis) * BoxProjection(view.boxMin, view.boxMax));
            data.params[i] = { 1.0f / static_cast<float>(map.resolution), view.texelWorld,
                               1.0f / (view.boxMax.z - view.boxMin.z), 1.0f };
        }
        m_cb.Update(ctx, data);
        m_dirty = false;
    }
    m_cb.BindPS(ctx, cbSlot);
    ID3D11ShaderResourceView* srvs[MapCount] = {};
    for (int i = 0; i < MapCount; ++i)
        if (m_maps[i].valid)
            srvs[i] = m_maps[i].srv[m_maps[i].front].Get();
    ctx->PSSetShaderResources(texSlot, MapCount, srvs);
}

void FarSunShadow::Unbind(ID3D11DeviceContext* ctx, UINT texSlot) const
{
    ID3D11ShaderResourceView* srvs[MapCount] = {};
    ctx->PSSetShaderResources(texSlot, MapCount, srvs);
}

} // namespace SE
