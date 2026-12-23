#include "Engine/Renderer/CascadedShadowMap.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Core/HResult.h"
#include <cfloat>
#include <cmath>
#include <algorithm>

namespace SE {

using namespace DirectX;

bool CascadedShadowMap::Init(Rhi::Device& device, ShaderLibrary& shaders, uint32_t resolution)
{
    m_resolution = resolution;

    m_opaquePerm = shaders.Get("Engine/Shaders/ShadowDepth.hlsl");
    if (!m_opaquePerm) { SE_LOG_ERROR("CSM: failed to compile ShadowDepth.hlsl"); return false; }
    m_cutoutPerm = shaders.Get("Engine/Shaders/ShadowDepth.hlsl", { { "SHADOW_ALPHA_TEST", "1" } });
    if (!m_cutoutPerm) { SE_LOG_ERROR("CSM: failed to compile ShadowDepth.hlsl (cutout)"); return false; }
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
    SE_HR(D3D11(device)->CreateTexture2D(&td, nullptr, &m_depthTex));

    // Per-cascade DSVs (one slice each)
    for (int i = 0; i < CSM_NUM_CASCADES; ++i)
    {
        D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
        dsvDesc.Format        = DXGI_FORMAT_D16_UNORM;
        dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        dsvDesc.Texture2DArray.FirstArraySlice = (UINT)i;
        dsvDesc.Texture2DArray.ArraySize       = 1;
        SE_HR(D3D11(device)->CreateDepthStencilView(m_depthTex.Get(), &dsvDesc, &m_dsv[i]));
    }

    // SRV: whole array
    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format                         = DXGI_FORMAT_R16_UNORM;
    srvDesc.ViewDimension                  = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    srvDesc.Texture2DArray.MipLevels       = 1;
    srvDesc.Texture2DArray.ArraySize       = CSM_NUM_CASCADES;
    srvDesc.Texture2DArray.FirstArraySlice = 0;
    SE_HR(D3D11(device)->CreateShaderResourceView(m_depthTex.Get(), &srvDesc, &m_srv));

    // Lightweight 512x512 1-slice Texture2DArray for reflection probe captures (0.5 MiB).
    D3D11_TEXTURE2D_DESC ptd = td;
    ptd.Width     = k_probeResolution;
    ptd.Height    = k_probeResolution;
    ptd.ArraySize = 1;
    SE_HR(D3D11(device)->CreateTexture2D(&ptd, nullptr, &m_probeDepthTex));
    D3D11_DEPTH_STENCIL_VIEW_DESC pdsv = {};
    pdsv.Format                         = DXGI_FORMAT_D16_UNORM;
    pdsv.ViewDimension                  = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
    pdsv.Texture2DArray.FirstArraySlice = 0;
    pdsv.Texture2DArray.ArraySize       = 1;
    SE_HR(D3D11(device)->CreateDepthStencilView(m_probeDepthTex.Get(), &pdsv, &m_probeDSV));
    D3D11_SHADER_RESOURCE_VIEW_DESC psrv = srvDesc;
    psrv.Texture2DArray.ArraySize = 1;
    SE_HR(D3D11(device)->CreateShaderResourceView(m_probeDepthTex.Get(), &psrv, &m_probeSRV));

    // PCF comparison sampler
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter         = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
    sd.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
    sd.BorderColor[0] = sd.BorderColor[1] = sd.BorderColor[2] = sd.BorderColor[3] = 1.0f;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    SE_HR(D3D11(device)->CreateSamplerState(&sd, &m_shadowSampler));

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
    SE_HR(D3D11(device)->CreateRasterizerState(&rsDesc, &m_shadowRS));

    rsDesc.CullMode = D3D11_CULL_NONE;
    SE_HR(D3D11(device)->CreateRasterizerState(&rsDesc, &m_cutoutRS));

    if (!m_cb.Create(device))    return false;
    if (!m_csmCB.Create(device)) return false;
    SE_LOG_INFO("CSM: initialised %d cascades @ %ux%u (D16_UNORM)", CSM_NUM_CASCADES, resolution, resolution);
    return true;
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

    XMVECTOR dir = XMVector3Normalize(XMLoadFloat3(&lightDir));
    XMStoreFloat3(&m_toLight, dir);
    XMVECTOR up  = XMVectorSet(0, 1, 0, 0);
    if (fabsf(XMVectorGetY(dir)) > 0.99f)
        up = XMVectorSet(0, 0, 1, 0);

    // Rotation-only light basis (world -> light space looking away from the sun).
    // Independent of camera position/orientation so texel grid stays locked in world space.
    const XMMATRIX lightBasis = XMMatrixLookToLH(XMVectorZero(), XMVectorNegate(dir), up);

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

        // Quantize radius to 1/16 m so floating-point noise during rotation cannot alter texel size.
        const float r     = (std::max)(ceilf(sphereRadius * 16.0f) / 16.0f, 1e-3f);
        const float texel = (2.0f * r) / static_cast<float>(m_resolution);

        // Snap the sphere centre in light space to integer texel multiples, then build
        // symmetric [cx - r, cx + r] x [cy - r, cy + r] ortho bounds. Every world point
        // now projects to the exact same sub-texel coordinate under camera translation and rotation.
        const XMVECTOR lightCenter = XMVector3TransformCoord(center, lightBasis);
        const float cx = floorf(XMVectorGetX(lightCenter) / texel) * texel;
        const float cy = floorf(XMVectorGetY(lightCenter) / texel) * texel;
        const float cz = XMVectorGetZ(lightCenter);

        // Keep Z range tight around the cascade sphere (+2 m margin) for maximum D16_UNORM
        // precision; DepthClipEnable=FALSE pancakes sunward occluders to z=0.
        const float zPad = 2.0f;
        const float minZ = cz - r - zPad;
        const float maxZ = cz + r + zPad;

        const XMMATRIX lightProj = XMMatrixOrthographicOffCenterLH(
            cx - r, cx + r, cy - r, cy + r, minZ, maxZ);

        m_cascadeVP[c]  = XMMatrixMultiply(lightBasis, lightProj);
        m_texelWorld[c] = texel;
        m_depthScale[c] = 1.0f / (std::max)(maxZ - minZ, 1e-3f);
    }
}

void CascadedShadowMap::BeginCascade(ID3D11DeviceContext* ctx, int cascade)
{
    m_currentCascade = cascade;
    m_cascadeFrustum.ExtractFromVP(m_cascadeVP[cascade]);

    if (cascade == 0)
    {
        // Unbind SRV slot 3 defensively before binding cascade DSVs.
        Unbind(ctx);
        UINT numVPs = 1;
        ctx->RSGetViewports(&numVPs, &m_savedVP);
        ctx->OMGetRenderTargets(1, &m_savedRTV, &m_savedDSV);
        ctx->RSGetState(&m_savedRS);
    }

    D3D11_VIEWPORT vp = {};
    vp.Width    = (float)m_resolution;
    vp.Height   = (float)m_resolution;
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);

    ID3D11RenderTargetView* nullRTV = nullptr;
    ctx->OMSetRenderTargets(1, &nullRTV, m_dsv[cascade].Get());
    ctx->ClearDepthStencilView(m_dsv[cascade].Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);

    ShadowCBData cb;
    XMStoreFloat4x4(&cb.viewProj, m_cascadeVP[cascade]);
    m_cb.Update(ctx, cb);
    m_cb.BindVS(ctx, 0);
}

uint32_t CascadedShadowMap::DrawCasters(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                                        const ShadowCasterList& casters)
{
    ShadowPassConfig cfg;
    cfg.opaqueVS = m_opaquePerm->vs.Get();
    cfg.opaquePS = nullptr; // depth-only 2x fast-Z path for opaque casters
    cfg.cutoutVS = m_cutoutPerm->vs.Get();
    cfg.cutoutPS = m_cutoutPerm->ps.Get();
    cfg.opaqueRS      = m_shadowRS.Get();
    cfg.cutoutRS      = m_cutoutRS.Get();
    cfg.facing        = { m_toLight.x, m_toLight.y, m_toLight.z, 0.0f };
    cfg.skipNearPlane = true; // pancaking clamps sunward casters to z=0 instead of clipping
    cfg.minCasterSize = (m_currentCascade >= 1) ? (1.5f * m_texelWorld[m_currentCascade]) : 0.0f;
    return batcher.DrawPass(ctx, casters, m_cascadeFrustum, cfg);
}

void CascadedShadowMap::EndCascade(ID3D11DeviceContext* ctx)
{
    // Only restore on the last cascade
    if (m_currentCascade == CSM_NUM_CASCADES - 1)
    {
        ctx->OMSetRenderTargets(1, &m_savedRTV, m_savedDSV);
        ctx->RSSetViewports(1, &m_savedVP);
        ctx->RSSetState(m_savedRS);
        if (m_savedRTV) { m_savedRTV->Release(); m_savedRTV = nullptr; }
        if (m_savedDSV) { m_savedDSV->Release(); m_savedDSV = nullptr; }
        if (m_savedRS)  { m_savedRS->Release();  m_savedRS  = nullptr; }
    }
}

uint32_t CascadedShadowMap::RenderProbeShadow(ID3D11DeviceContext* ctx, ShadowBatcher& batcher,
                                              const ShadowCasterList& casters,
                                              XMFLOAT3 lightDir,
                                              XMMATRIX probeView, XMMATRIX probeProj,
                                              float nearZ, float maxRange)
{
    m_probeMode = true;
    m_probeFar  = (std::max)(maxRange, nearZ + 1.0f);

    XMVECTOR dir = XMVector3Normalize(XMLoadFloat3(&lightDir));
    XMStoreFloat3(&m_toLight, dir);
    XMVECTOR up = XMVectorSet(0, 1, 0, 0);
    if (fabsf(XMVectorGetY(dir)) > 0.99f)
        up = XMVectorSet(0, 0, 1, 0);
    const XMMATRIX lightBasis = XMMatrixLookToLH(XMVectorZero(), XMVectorNegate(dir), up);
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
    cfg.facing        = { m_toLight.x, m_toLight.y, m_toLight.z, 0.0f };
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
