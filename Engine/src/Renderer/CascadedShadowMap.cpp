#include "Engine/Renderer/CascadedShadowMap.h"
#include "Engine/Core/Logger.h"
#include <cfloat>
#include <cmath>
#include <algorithm>

namespace SE {

using namespace DirectX;

namespace {

constexpr float k_lightStep = 0.05f * XM_PI / 180.0f; // sun movement that dates a cached cascade
constexpr float k_lightJump = 0.25f * XM_PI / 180.0f; // redraws it without waiting for its turn
constexpr float k_levelDepthPad = 2.0f;
constexpr int   k_refitFrames = 30; // steady zoom before a cascade gives up its slack

int32_t PositiveMod(int32_t value, int32_t size)
{
    const int32_t rest = value % size;
    return rest < 0 ? rest + size : rest;
}

} // namespace

bool CascadedShadowMap::Init(ID3D11Device* device, ShaderLibrary& shaders, uint32_t resolution)
{
    m_resolution = resolution;

    m_opaquePerm = shaders.Get(L"Engine/Shaders/ShadowDepth.hlsl");
    if (!m_opaquePerm) { SE_LOG_ERROR("CSM: failed to compile ShadowDepth.hlsl"); return false; }
    m_cutoutPerm = shaders.Get(L"Engine/Shaders/ShadowDepth.hlsl", { { "SHADOW_ALPHA_TEST", "1" } });
    if (!m_cutoutPerm) { SE_LOG_ERROR("CSM: failed to compile ShadowDepth.hlsl (cutout)"); return false; }
    m_resolvePerm = shaders.Get(L"Engine/Shaders/ShadowCacheResolve.hlsl");
    if (!m_resolvePerm) { SE_LOG_ERROR("CSM: failed to compile ShadowCacheResolve.hlsl"); return false; }
    // Texture2DArray: one D16_UNORM slice per cascade (4 x 2048^2 = 32 MiB, -33% VRAM
    // and -50% bandwidth/cascade vs 3 x 2048^2 D32_FLOAT).
    D3D11_TEXTURE2D_DESC td = {};
    td.Width      = resolution;
    td.Height     = resolution;
    td.MipLevels  = 1;
    td.ArraySize  = CSM_NUM_CASCADES;
    td.Format     = DXGI_FORMAT_R16_TYPELESS;
    td.SampleDesc = { 1, 0 };
    td.Usage      = D3D11_USAGE_DEFAULT;
    td.BindFlags  = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    SE_HR(device->CreateTexture2D(&td, nullptr, &m_depthTex));

    // Per-cascade DSVs (one slice each)
    for (int i = 0; i < CSM_NUM_CASCADES; ++i)
    {
        D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
        dsvDesc.Format        = DXGI_FORMAT_D16_UNORM;
        dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        dsvDesc.Texture2DArray.FirstArraySlice = (UINT)i;
        dsvDesc.Texture2DArray.ArraySize       = 1;
        SE_HR(device->CreateDepthStencilView(m_depthTex.Get(), &dsvDesc, &m_dsv[i]));
    }

    // SRV: whole array
    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format                         = DXGI_FORMAT_R16_UNORM;
    srvDesc.ViewDimension                  = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    srvDesc.Texture2DArray.MipLevels       = 1;
    srvDesc.Texture2DArray.ArraySize       = CSM_NUM_CASCADES;
    srvDesc.Texture2DArray.FirstArraySlice = 0;
    SE_HR(device->CreateShaderResourceView(m_depthTex.Get(), &srvDesc, &m_srv));

    // Static depth cache, same layout (64 MiB). D32_FLOAT: its depth range is the whole level's,
    // so it survives camera movement along the light.
    D3D11_TEXTURE2D_DESC cacheDesc = td;
    cacheDesc.Format = DXGI_FORMAT_R32_TYPELESS;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> cacheTex;
    SE_HR(device->CreateTexture2D(&cacheDesc, nullptr, &cacheTex));
    for (int i = 0; i < CSM_NUM_CASCADES; ++i)
    {
        D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
        dsvDesc.Format        = DXGI_FORMAT_D32_FLOAT;
        dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        dsvDesc.Texture2DArray.FirstArraySlice = (UINT)i;
        dsvDesc.Texture2DArray.ArraySize       = 1;
        SE_HR(device->CreateDepthStencilView(cacheTex.Get(), &dsvDesc, &m_cacheDSV[i]));
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC cacheSrvDesc = srvDesc;
    cacheSrvDesc.Format = DXGI_FORMAT_R32_FLOAT;
    SE_HR(device->CreateShaderResourceView(cacheTex.Get(), &cacheSrvDesc, &m_cacheSRV));

    D3D11_DEPTH_STENCIL_DESC overwrite = {};
    overwrite.DepthEnable    = TRUE;
    overwrite.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    overwrite.DepthFunc      = D3D11_COMPARISON_ALWAYS;
    SE_HR(device->CreateDepthStencilState(&overwrite, &m_overwriteDSS));

    // Lightweight 512x512 1-slice Texture2DArray for reflection probe captures (0.5 MiB).
    D3D11_TEXTURE2D_DESC ptd = td;
    ptd.Width     = k_probeResolution;
    ptd.Height    = k_probeResolution;
    ptd.ArraySize = 1;
    SE_HR(device->CreateTexture2D(&ptd, nullptr, &m_probeDepthTex));
    D3D11_DEPTH_STENCIL_VIEW_DESC pdsv = {};
    pdsv.Format                         = DXGI_FORMAT_D16_UNORM;
    pdsv.ViewDimension                  = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
    pdsv.Texture2DArray.FirstArraySlice = 0;
    pdsv.Texture2DArray.ArraySize       = 1;
    SE_HR(device->CreateDepthStencilView(m_probeDepthTex.Get(), &pdsv, &m_probeDSV));
    D3D11_SHADER_RESOURCE_VIEW_DESC psrv = srvDesc;
    psrv.Texture2DArray.ArraySize = 1;
    SE_HR(device->CreateShaderResourceView(m_probeDepthTex.Get(), &psrv, &m_probeSRV));

    // PCF comparison sampler
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter         = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
    sd.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
    sd.BorderColor[0] = sd.BorderColor[1] = sd.BorderColor[2] = sd.BorderColor[3] = 1.0f;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    SE_HR(device->CreateSamplerState(&sd, &m_shadowSampler));

    // Rasterizer states: DepthClipEnable=FALSE enables hardware depth pancaking (sunward
    // casters ahead of minZ clamp to z=0 instead of clipping), keeping the ortho Z range tight.
    // Moderate slope bias + receiver normal-offset replaces the old 4000 DepthBias.
    D3D11_RASTERIZER_DESC rsDesc = {};
    rsDesc.FillMode              = D3D11_FILL_SOLID;
    rsDesc.CullMode              = D3D11_CULL_BACK;
    rsDesc.DepthBias             = 0;
    rsDesc.DepthBiasClamp        = 0.0f;
    rsDesc.SlopeScaledDepthBias  = 1.25f;
    rsDesc.DepthClipEnable       = FALSE;
    SE_HR(device->CreateRasterizerState(&rsDesc, &m_shadowRS));

    rsDesc.CullMode = D3D11_CULL_NONE;
    SE_HR(device->CreateRasterizerState(&rsDesc, &m_cutoutRS));

    if (!m_cb.Create(device))    return false;
    if (!m_resolveCB.Create(device)) return false;
    if (!m_csmCB.Create(device)) return false;
    SE_LOG_INFO("CSM: initialised %d cascades @ %ux%u (D16_UNORM)", CSM_NUM_CASCADES, resolution, resolution);
    return true;
}

// A cascade keeps its light direction until the sun has moved a step; the most outdated one
// follows per frame.
void CascadedShadowMap::FollowLight(FXMVECTOR toLight)
{
    float lag[CSM_NUM_CASCADES];
    int   next = 0;
    for (int c = 0; c < CSM_NUM_CASCADES; ++c)
    {
        lag[c] = XMVectorGetX(XMVector3Length(XMVectorSubtract(toLight, XMLoadFloat3(&m_cache[c].toLight))));
        if (lag[c] > lag[next])
            next = c;
    }
    for (int c = 0; c < CSM_NUM_CASCADES; ++c)
    {
        StaticCache& cache = m_cache[c];
        const float  allowed = c == next ? k_lightStep : k_lightJump;
        if (cache.valid && lag[c] <= allowed)
            continue;
        cache.valid = false;
        XMStoreFloat3(&cache.toLight, toLight);
        XMStoreFloat4x4(&cache.basis, ShadowLightBasis(toLight));
    }
}

// A zooming camera keeps the radius while the slice still fits without wasting much of the map,
// and growing takes some headroom, so the cache is not redrawn every frame. Once the zoom rests,
// the cascades return to the exact size, one per frame.
void CascadedShadowMap::FitRadius(int cascade, float sphereRadius)
{
    StaticCache& cache = m_cache[cascade];
    // Quantize to 1/16 m so floating-point noise during rotation cannot alter texel size.
    const float fit = (std::max)(ceilf(sphereRadius * 16.0f) / 16.0f, 1e-3f);
    const int   refitFrames = k_refitFrames + cascade;
    cache.steadyFrames = fit == cache.fit ? (std::min)(cache.steadyFrames + 1, refitFrames) : 0;
    cache.fit = fit;

    const bool grows = fit > cache.radius;
    const bool rests = cache.steadyFrames == refitFrames;
    if (fit == cache.radius || (!rests && !grows && fit >= 0.85f * cache.radius))
        return;
    const bool zoomingOut = !rests && grows && cache.valid && fit < 1.1f * cache.radius;
    cache.radius = zoomingOut ? 1.1f * fit : fit;
    cache.valid  = false;
}

void CascadedShadowMap::Update(XMFLOAT3 lightDir,
                                XMMATRIX cameraView,
                                XMMATRIX cameraProj,
                                float cameraNear, float cameraFar)
{
    const bool orthographic = XMVectorGetW(cameraProj.r[3]) != 0.0f;
    m_orthographic = orthographic;
    m_probeMode    = false;
    if (orthographic)
    {
        const float depthScale = XMVectorGetZ(cameraProj.r[2]);
        const float depthOffset = XMVectorGetZ(cameraProj.r[3]);
        cameraNear = -depthOffset / depthScale;
        cameraFar = (1.0f - depthOffset) / depthScale;
    }
    else
    {
        // Decouple near cascade split from ultra-small cameraNear (e.g. 0.03-0.05 m)
        // so logarithmic splits don't collapse Cascade 0 onto the bumper.
        if (cameraFar > 0.25f)
            cameraNear = (std::max)(cameraNear, 0.25f);
        cameraFar = (std::max)(cameraFar, cameraNear + 0.1f);
    }
    // PSSM for perspective; linear slices for the parallel ortho volume,
    // including its negative near plane. Log splits cannot represent that.
    for (int i = 0; i <= CSM_NUM_CASCADES; ++i)
    {
        float p = (float)i / (float)CSM_NUM_CASCADES;
        float linSplit = cameraNear + (cameraFar - cameraNear) * p;
        float logSplit = orthographic ? linSplit : cameraNear * powf(cameraFar / cameraNear, p);
        m_splits[i] = splitLambda * logSplit + (1.0f - splitLambda) * linSplit;
    }

    FollowLight(XMVector3Normalize(XMLoadFloat3(&lightDir)));

    // Inverse camera view to unproject frustum corners
    XMMATRIX invView = XMMatrixInverse(nullptr, cameraView);

    // Get camera aspect and fov from projection matrix
    // proj[0][0] = 1/(aspect*tan(fov/2)), proj[1][1] = 1/tan(fov/2)
    float tanHalfFovY = 1.0f / XMVectorGetY(cameraProj.r[1]);
    float tanHalfFovX = 1.0f / XMVectorGetX(cameraProj.r[0]);

    for (int c = 0; c < CSM_NUM_CASCADES; ++c)
    {
        float nearZ = m_splits[c];
        float farZ  = m_splits[c + 1];

        // 8 frustum corners in view space
        XMFLOAT3 corners[8];
        float xn = tanHalfFovX, yn = tanHalfFovY;
        float xf = tanHalfFovX, yf = tanHalfFovY;
        if (!orthographic)
        {
            xn *= nearZ; yn *= nearZ;
            xf *= farZ;  yf *= farZ;
        }
        corners[0] = { -xn, -yn, nearZ };
        corners[1] = {  xn, -yn, nearZ };
        corners[2] = {  xn,  yn, nearZ };
        corners[3] = { -xn,  yn, nearZ };
        corners[4] = { -xf, -yf, farZ  };
        corners[5] = {  xf, -yf, farZ  };
        corners[6] = {  xf,  yf, farZ  };
        corners[7] = { -xf,  yf, farZ  };

        // Transform to world space and compute the rotation-invariant bounding sphere.
        XMFLOAT3 worldCorners[8];
        XMVECTOR center = XMVectorZero();
        for (int i = 0; i < 8; ++i)
        {
            XMVECTOR v = XMVector3TransformCoord(XMLoadFloat3(&corners[i]), invView);
            XMStoreFloat3(&worldCorners[i], v);
            center = XMVectorAdd(center, v);
        }
        center = XMVectorScale(center, 1.0f / 8.0f);

        float sphereRadius = 0.0f;
        for (int i = 0; i < 8; ++i)
        {
            XMVECTOR delta = XMVectorSubtract(XMLoadFloat3(&worldCorners[i]), center);
            sphereRadius = (std::max)(sphereRadius, XMVectorGetX(XMVector3Length(delta)));
        }

        FitRadius(c, sphereRadius);
        StaticCache& cache = m_cache[c];
        const float r     = cache.radius;
        const float texel = (2.0f * r) / static_cast<float>(m_resolution);
        const XMMATRIX lightBasis = XMLoadFloat4x4(&cache.basis);

        // Snap the sphere centre in light space to integer texel multiples, then build
        // symmetric [cx - r, cx + r] x [cy - r, cy + r] ortho bounds. Every world point
        // now projects to the exact same sub-texel coordinate under camera translation and rotation.
        const XMVECTOR lightCenter = XMVector3TransformCoord(center, lightBasis);
        const int32_t half = static_cast<int32_t>(m_resolution / 2);
        const int32_t tx = static_cast<int32_t>(floorf(XMVectorGetX(lightCenter) / texel));
        const int32_t ty = static_cast<int32_t>(floorf(XMVectorGetY(lightCenter) / texel));
        cache.wanted = { tx - half, -(ty + half) };
        const float cx = static_cast<float>(tx) * texel;
        const float cy = static_cast<float>(ty) * texel;
        const float cz = XMVectorGetZ(lightCenter);

        // Keep Z range tight around the cascade sphere (+2 m margin) for maximum D16_UNORM
        // precision; DepthClipEnable=FALSE pancakes sunward occluders to z=0.
        const float zPad = 2.0f;
        const float minZ = cz - r - zPad;
        const float maxZ = cz + r + zPad;

        const XMMATRIX lightProj = XMMatrixOrthographicOffCenterLH(
            cx - r, cx + r, cy - r, cy + r, minZ, maxZ);

        cache.mapMinZ   = minZ;
        cache.mapMaxZ   = maxZ;
        m_cascadeVP[c]  = XMMatrixMultiply(lightBasis, lightProj);
        m_texelWorld[c] = texel;
        m_depthScale[c] = 1.0f / (std::max)(maxZ - minZ, 1e-3f);
    }
}

uint32_t CascadedShadowMap::Render(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                                   const ShadowCasterList& casters)
{
    // Unbind SRV slot 3 defensively before binding cascade DSVs.
    Unbind(ctx);
    UINT numVPs = 1;
    D3D11_VIEWPORT savedVP = {};
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> savedRTV;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilView> savedDSV;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState>  savedRS;
    ctx->RSGetViewports(&numVPs, &savedVP);
    ctx->OMGetRenderTargets(1, &savedRTV, &savedDSV);
    ctx->RSGetState(&savedRS);

    uint32_t draws = 0;
    ID3D11RenderTargetView* nullRTV = nullptr;
    for (int c = 0; c < CSM_NUM_CASCADES; ++c)
    {
        StaticCache& cache = m_cache[c];
        draws += UpdateStaticCache(ctx, batcher, casters, c);

        D3D11_VIEWPORT vp = {};
        vp.Width    = static_cast<float>(m_resolution);
        vp.Height   = static_cast<float>(m_resolution);
        vp.MaxDepth = 1.0f;
        ctx->RSSetViewports(1, &vp);
        ctx->OMSetRenderTargets(1, &nullRTV, m_dsv[c].Get());
        if (!cache.IsMapCurrent())
            ResolveCache(ctx, c);

        const uint32_t moving = DrawCasters(ctx, batcher, casters, c, m_cascadeVP[c], ShadowCasterSet::Moving);
        cache.resolved = moving == 0;
        draws += moving;
    }

    ctx->OMSetRenderTargets(1, savedRTV.GetAddressOf(), savedDSV.Get());
    ctx->RSSetViewports(1, &savedVP);
    ctx->RSSetState(savedRS.Get());
    return draws;
}

uint32_t CascadedShadowMap::UpdateStaticCache(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                                              const ShadowCasterList& casters, int cascade)
{
    StaticCache&  cache = m_cache[cascade];
    const int32_t size  = static_cast<int32_t>(m_resolution);
    const int32_t moved = (std::max)(std::abs(cache.wanted.u - cache.drawn.u),
                                     std::abs(cache.wanted.v - cache.drawn.v));
    if (!cache.valid || cache.casterHash != casters.LevelHash() || moved >= size)
        return RedrawCache(ctx, batcher, casters, cascade);
    return moved > 0 ? ScrollCache(ctx, batcher, casters, cascade) : 0;
}

uint32_t CascadedShadowMap::RedrawCache(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                                        const ShadowCasterList& casters, int cascade)
{
    StaticCache&  cache = m_cache[cascade];
    const int32_t size  = static_cast<int32_t>(m_resolution);
    const Window  to    = cache.wanted;
    cache.valid      = true;
    cache.resolved   = false;
    cache.casterHash = casters.LevelHash();
    cache.drawn      = to;
    cache.minZ = 0.0f;
    cache.maxZ = 1.0f;
    if (casters.LevelBounds().IsValid())
    {
        const AABB inLight = Frustum::TransformAABB(casters.LevelBounds(), XMLoadFloat4x4(&cache.basis));
        cache.minZ = inLight.min.z - k_levelDepthPad;
        cache.maxZ = inLight.max.z + k_levelDepthPad;
    }
    return DrawCacheRect(ctx, batcher, casters, cascade, to.u, to.v, to.u + size, to.v + size);
}

// Draws the columns exposed over the full height, then the exposed rows of the columns that stayed.
uint32_t CascadedShadowMap::ScrollCache(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                                        const ShadowCasterList& casters, int cascade)
{
    StaticCache&  cache = m_cache[cascade];
    const int32_t size  = static_cast<int32_t>(m_resolution);
    const Window  to    = cache.wanted;
    const int32_t du    = to.u - cache.drawn.u, dv = to.v - cache.drawn.v;
    uint32_t draws = 0;
    if (du != 0)
        draws += DrawCacheRect(ctx, batcher, casters, cascade,
                               du > 0 ? cache.drawn.u + size : to.u, to.v,
                               du > 0 ? to.u + size : cache.drawn.u, to.v + size);
    if (dv != 0)
        draws += DrawCacheRect(ctx, batcher, casters, cascade,
                               (std::max)(to.u, cache.drawn.u), dv > 0 ? cache.drawn.v + size : to.v,
                               (std::min)(to.u, cache.drawn.u) + size, dv > 0 ? to.v + size : cache.drawn.v);
    cache.drawn    = to;
    cache.resolved = false;
    return draws;
}

uint32_t CascadedShadowMap::DrawCacheRect(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                                          const ShadowCasterList& casters, int cascade,
                                          int32_t u0, int32_t v0, int32_t u1, int32_t v1)
{
    const StaticCache& cache = m_cache[cascade];
    const int32_t  size  = static_cast<int32_t>(m_resolution);
    const float    texel = m_texelWorld[cascade];
    const XMMATRIX basis = XMLoadFloat4x4(&cache.basis);
    ID3D11RenderTargetView* nullRTV = nullptr;
    ctx->OMSetRenderTargets(1, &nullRTV, m_cacheDSV[cascade].Get());

    // One piece per side of the texture's wrap-around, each its own box and viewport.
    uint32_t draws = 0;
    for (int32_t v = v0; v < v1;)
    {
        const int32_t y      = PositiveMod(v, size);
        const int32_t height = (std::min)(v1 - v, size - y);
        for (int32_t u = u0; u < u1;)
        {
            const int32_t x     = PositiveMod(u, size);
            const int32_t width = (std::min)(u1 - u, size - x);
            const D3D11_VIEWPORT vp = { static_cast<float>(x), static_cast<float>(y),
                                        static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f };
            ctx->RSSetViewports(1, &vp);
            DrawFullscreen(ctx, nullptr);
            const XMMATRIX proj = XMMatrixOrthographicOffCenterLH(
                static_cast<float>(u) * texel, static_cast<float>(u + width) * texel,
                static_cast<float>(-(v + height)) * texel, static_cast<float>(-v) * texel,
                cache.minZ, cache.maxZ);
            draws += DrawCasters(ctx, batcher, casters, cascade, XMMatrixMultiply(basis, proj),
                                 ShadowCasterSet::Level);
            u += width;
        }
        v += height;
    }
    return draws;
}

void CascadedShadowMap::ResolveCache(ID3D11DeviceContext* ctx, int cascade)
{
    StaticCache&  cache = m_cache[cascade];
    const int32_t size  = static_cast<int32_t>(m_resolution);
    const float   range = 1.0f / (cache.mapMaxZ - cache.mapMinZ);
    ResolveCBData data = {};
    data.origin[0]   = static_cast<uint32_t>(PositiveMod(cache.wanted.u, size));
    data.origin[1]   = static_cast<uint32_t>(PositiveMod(cache.wanted.v, size));
    data.resolution  = m_resolution;
    data.slice       = static_cast<uint32_t>(cascade);
    data.depthScale  = (cache.maxZ - cache.minZ) * range;
    data.depthOffset = (cache.minZ - cache.mapMinZ) * range;
    m_resolveCB.Update(ctx, data);
    m_resolveCB.BindPS(ctx, 0);
    ctx->PSSetShaderResources(0, 1, m_cacheSRV.GetAddressOf());
    DrawFullscreen(ctx, m_resolvePerm->ps.Get());
    ID3D11ShaderResourceView* nullSRV = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSRV);
    cache.resolvedWindow = cache.wanted;
    cache.resolvedMinZ   = cache.mapMinZ;
}

void CascadedShadowMap::DrawFullscreen(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps)
{
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> savedDSS;
    UINT savedRef = 0;
    ctx->OMGetDepthStencilState(&savedDSS, &savedRef);
    ctx->OMSetDepthStencilState(m_overwriteDSS.Get(), 0);
    ctx->RSSetState(m_cutoutRS.Get());
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(m_resolvePerm->vs.Get(), nullptr, 0);
    ctx->PSSetShader(ps, nullptr, 0);
    ctx->Draw(3, 0);
    ctx->OMSetDepthStencilState(savedDSS.Get(), savedRef);
}

uint32_t CascadedShadowMap::DrawCasters(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                                        const ShadowCasterList& casters, int cascade,
                                        FXMMATRIX viewProj, ShadowCasterSet set)
{
    ShadowCBData cb;
    XMStoreFloat4x4(&cb.viewProj, viewProj);
    m_cb.Update(ctx, cb);
    m_cb.BindVS(ctx, 0);
    Frustum frustum;
    frustum.ExtractFromVP(viewProj);

    const XMFLOAT3& toLight = m_cache[cascade].toLight;
    ShadowPassConfig cfg;
    cfg.opaqueVS = m_opaquePerm->vs.Get();
    cfg.opaquePS = nullptr; // depth-only 2x fast-Z path for opaque casters
    cfg.cutoutVS = m_cutoutPerm->vs.Get();
    cfg.cutoutPS = m_cutoutPerm->ps.Get();
    cfg.opaqueRS      = m_shadowRS.Get();
    cfg.cutoutRS      = m_cutoutRS.Get();
    cfg.facing        = { toLight.x, toLight.y, toLight.z, 0.0f };
    cfg.skipNearPlane = true; // pancaking clamps sunward casters to z=0 instead of clipping
    cfg.minCasterSize = (cascade >= 1) ? (1.5f * m_texelWorld[cascade]) : 0.0f;
    cfg.casterSet     = set;
    return batcher.DrawPass(ctx, casters, frustum, cfg);
}

uint32_t CascadedShadowMap::RenderProbeShadow(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                                              const ShadowCasterList& casters,
                                              XMFLOAT3 lightDir,
                                              XMMATRIX probeView, XMMATRIX probeProj,
                                              float nearZ, float maxRange)
{
    m_probeMode = true;
    m_probeFar  = (std::max)(maxRange, nearZ + 1.0f);

    const XMVECTOR dir = XMVector3Normalize(XMLoadFloat3(&lightDir));
    XMFLOAT3 toLight;
    XMStoreFloat3(&toLight, dir);
    const XMMATRIX lightBasis = ShadowLightBasis(dir);
    const XMMATRIX invView    = XMMatrixInverse(nullptr, probeView);

    const float tanHalfFovY = 1.0f / XMVectorGetY(probeProj.r[1]);
    const float tanHalfFovX = 1.0f / XMVectorGetX(probeProj.r[0]);
    const float xn = tanHalfFovX * nearZ, yn = tanHalfFovY * nearZ;
    const float xf = tanHalfFovX * m_probeFar, yf = tanHalfFovY * m_probeFar;
    const XMFLOAT3 corners[8] = {
        { -xn, -yn, nearZ }, { xn, -yn, nearZ }, { xn, yn, nearZ }, { -xn, yn, nearZ },
        { -xf, -yf, m_probeFar }, { xf, -yf, m_probeFar }, { xf, yf, m_probeFar }, { -xf, yf, m_probeFar }
    };
    XMFLOAT3 worldCorners[8];
    XMVECTOR center = XMVectorZero();
    for (int i = 0; i < 8; ++i)
    {
        XMVECTOR v = XMVector3TransformCoord(XMLoadFloat3(&corners[i]), invView);
        XMStoreFloat3(&worldCorners[i], v);
        center = XMVectorAdd(center, v);
    }
    center = XMVectorScale(center, 1.0f / 8.0f);
    float r = 1.0f;
    for (int i = 0; i < 8; ++i)
        r = (std::max)(r, XMVectorGetX(XMVector3Length(XMVectorSubtract(XMLoadFloat3(&worldCorners[i]), center))));

    const XMVECTOR lc = XMVector3TransformCoord(center, lightBasis);
    const float cx = XMVectorGetX(lc), cy = XMVectorGetY(lc), cz = XMVectorGetZ(lc);
    const float minZ = cz - r - 2.0f, maxZ = cz + r + 2.0f;
    m_probeVP         = XMMatrixMultiply(lightBasis, XMMatrixOrthographicOffCenterLH(cx - r, cx + r, cy - r, cy + r, minZ, maxZ));
    m_probeTexelWorld = (2.0f * r) / static_cast<float>(k_probeResolution);
    m_probeDepthScale = 1.0f / (std::max)(maxZ - minZ, 1e-3f);

    Unbind(ctx);
    D3D11_VIEWPORT savedVP = {}; UINT numVPs = 1;
    ID3D11RenderTargetView* savedRTV = nullptr;
    ID3D11DepthStencilView* savedDSV = nullptr;
    ID3D11RasterizerState*  savedRS  = nullptr;
    ctx->RSGetViewports(&numVPs, &savedVP);
    ctx->OMGetRenderTargets(1, &savedRTV, &savedDSV);
    ctx->RSGetState(&savedRS);

    D3D11_VIEWPORT vp = {};
    vp.Width    = static_cast<float>(k_probeResolution);
    vp.Height   = static_cast<float>(k_probeResolution);
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
    ID3D11RenderTargetView* nullRTV = nullptr;
    ctx->OMSetRenderTargets(1, &nullRTV, m_probeDSV.Get());
    ctx->ClearDepthStencilView(m_probeDSV.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);

    ShadowCBData cb;
    XMStoreFloat4x4(&cb.viewProj, m_probeVP);
    m_cb.Update(ctx, cb);
    m_cb.BindVS(ctx, 0);

    Frustum frustum;
    frustum.ExtractFromVP(m_probeVP);
    ShadowPassConfig cfg;
    cfg.opaqueVS      = m_opaquePerm->vs.Get();
    cfg.opaquePS      = nullptr;
    cfg.cutoutVS      = m_cutoutPerm->vs.Get();
    cfg.cutoutPS      = m_cutoutPerm->ps.Get();
    cfg.opaqueRS      = m_shadowRS.Get();
    cfg.cutoutRS      = m_cutoutRS.Get();
    cfg.facing        = { toLight.x, toLight.y, toLight.z, 0.0f };
    cfg.skipNearPlane = true;
    cfg.minCasterSize = 1.5f * m_probeTexelWorld;
    const uint32_t draws = batcher.DrawPass(ctx, casters, frustum, cfg);

    ctx->OMSetRenderTargets(1, &savedRTV, savedDSV);
    ctx->RSSetViewports(1, &savedVP);
    ctx->RSSetState(savedRS);
    if (savedRTV) savedRTV->Release();
    if (savedDSV) savedDSV->Release();
    if (savedRS)  savedRS->Release();
    return draws;
}

void CascadedShadowMap::BindForLitPass(ID3D11DeviceContext* ctx, bool temporalActive)
{
    CSMCBData data = {};
    if (m_probeMode)
    {
        for (int i = 0; i < CSM_NUM_CASCADES; ++i)
        {
            XMStoreFloat4x4(&data.cascadeVP[i], m_probeVP);
            data.splitDistances[i] = m_probeFar;
            data.texelSizes[i]     = m_probeTexelWorld;
            data.depthScales[i]    = m_probeDepthScale;
        }
        data.csmInfo[0] = 1.0f / static_cast<float>(k_probeResolution);
        data.csmInfo[1] = m_probeFar * 0.88f;
        data.csmInfo[2] = m_probeFar;
        data.csmInfo[3] = 0.0f;

        m_csmCB.Update(ctx, data);
        m_csmCB.BindPS(ctx, 6);
        ID3D11ShaderResourceView* srv = m_probeSRV.Get();
        ctx->PSSetShaderResources(3, 1, &srv);
        ctx->PSSetSamplers(1, 1, m_shadowSampler.GetAddressOf());
        return;
    }

    // Update CSM cbuffer
    for (int i = 0; i < CSM_NUM_CASCADES; ++i)
    {
        XMStoreFloat4x4(&data.cascadeVP[i], m_cascadeVP[i]);
        data.splitDistances[i] = m_splits[i + 1];
        data.texelSizes[i]     = m_texelWorld[i];
        data.depthScales[i]    = m_depthScale[i];
    }
    const float shadowFar = m_splits[CSM_NUM_CASCADES];
    const float fadeStart = m_orthographic ? 1e9f : shadowFar * 0.88f;
    const float fadeEnd   = m_orthographic ? 1e9f : shadowFar;
    data.csmInfo[0] = 1.0f / static_cast<float>(m_resolution);
    data.csmInfo[1] = fadeStart;
    data.csmInfo[2] = fadeEnd;
    data.csmInfo[3] = temporalActive ? 1.0f : 0.0f;

    m_csmCB.Update(ctx, data);
    m_csmCB.BindPS(ctx, 6);

    // Bind shadow array and sampler
    ID3D11ShaderResourceView* srv = m_srv.Get();
    ctx->PSSetShaderResources(3, 1, &srv);
    ctx->PSSetSamplers(1, 1, m_shadowSampler.GetAddressOf());
}

void CascadedShadowMap::Unbind(ID3D11DeviceContext* ctx)
{
    ID3D11ShaderResourceView* nullSrv = nullptr;
    ctx->PSSetShaderResources(3, 1, &nullSrv);
}

} // namespace SE
