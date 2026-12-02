#include "Engine/Renderer/CascadedShadowMap.h"
#include "Engine/Core/Logger.h"
#include <cfloat>
#include <cmath>
#include <algorithm>

namespace SE {

using namespace DirectX;

bool CascadedShadowMap::Init(ID3D11Device* device, ShaderLibrary& shaders, uint32_t resolution)
{
    m_resolution = resolution;

    m_opaquePerm = shaders.Get(L"Engine/Shaders/ShadowDepth.hlsl");
    if (!m_opaquePerm) { SE_LOG_ERROR("CSM: failed to compile ShadowDepth.hlsl"); return false; }
    m_cutoutPerm = shaders.Get(L"Engine/Shaders/ShadowDepth.hlsl", { { "SHADOW_ALPHA_TEST", "1" } });
    if (!m_cutoutPerm) { SE_LOG_ERROR("CSM: failed to compile ShadowDepth.hlsl (cutout)"); return false; }
    // Texture2DArray: one slice per cascade
    D3D11_TEXTURE2D_DESC td = {};
    td.Width      = resolution;
    td.Height     = resolution;
    td.MipLevels  = 1;
    td.ArraySize  = CSM_NUM_CASCADES;
    td.Format     = DXGI_FORMAT_R32_TYPELESS;
    td.SampleDesc = { 1, 0 };
    td.Usage      = D3D11_USAGE_DEFAULT;
    td.BindFlags  = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    SE_HR(device->CreateTexture2D(&td, nullptr, &m_depthTex));

    // Per-cascade DSVs (one slice each)
    for (int i = 0; i < CSM_NUM_CASCADES; ++i)
    {
        D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
        dsvDesc.Format        = DXGI_FORMAT_D32_FLOAT;
        dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        dsvDesc.Texture2DArray.FirstArraySlice = (UINT)i;
        dsvDesc.Texture2DArray.ArraySize       = 1;
        SE_HR(device->CreateDepthStencilView(m_depthTex.Get(), &dsvDesc, &m_dsv[i]));
    }

    // SRV: whole array
    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format                         = DXGI_FORMAT_R32_FLOAT;
    srvDesc.ViewDimension                  = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    srvDesc.Texture2DArray.MipLevels       = 1;
    srvDesc.Texture2DArray.ArraySize       = CSM_NUM_CASCADES;
    srvDesc.Texture2DArray.FirstArraySlice = 0;
    SE_HR(device->CreateShaderResourceView(m_depthTex.Get(), &srvDesc, &m_srv));

    // PCF comparison sampler
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter         = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
    sd.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
    sd.BorderColor[0] = sd.BorderColor[1] = sd.BorderColor[2] = sd.BorderColor[3] = 1.0f;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    SE_HR(device->CreateSamplerState(&sd, &m_shadowSampler));

    // Rasterizer states for shadow pass (opaque back-face culled; cutout two-sided).
    D3D11_RASTERIZER_DESC rsDesc = {};
    rsDesc.FillMode              = D3D11_FILL_SOLID;
    rsDesc.CullMode              = D3D11_CULL_BACK;
    rsDesc.DepthBias             = 4000;
    rsDesc.DepthBiasClamp        = 0.0f;
    rsDesc.SlopeScaledDepthBias  = 2.0f;
    rsDesc.DepthClipEnable       = TRUE;
    SE_HR(device->CreateRasterizerState(&rsDesc, &m_shadowRS));

    rsDesc.CullMode = D3D11_CULL_NONE;
    SE_HR(device->CreateRasterizerState(&rsDesc, &m_cutoutRS));

    if (!m_cb.Create(device))    return false;
    if (!m_csmCB.Create(device)) return false;
    SE_LOG_INFO("CSM: initialised %d cascades @ %ux%u", CSM_NUM_CASCADES, resolution, resolution);
    return true;
}

void CascadedShadowMap::Update(XMFLOAT3 lightDir,
                                XMMATRIX cameraView,
                                XMMATRIX cameraProj,
                                float cameraNear, float cameraFar)
{
    const bool orthographic = XMVectorGetW(cameraProj.r[3]) != 0.0f;
    if (orthographic)
    {
        const float depthScale = XMVectorGetZ(cameraProj.r[2]);
        const float depthOffset = XMVectorGetZ(cameraProj.r[3]);
        cameraNear = -depthOffset / depthScale;
        cameraFar = (1.0f - depthOffset) / depthScale;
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

    // Inverse camera view-proj to unproject frustum corners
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
            xf *= farZ; yf *= farZ;
        }
        corners[0] = { -xn, -yn, nearZ };
        corners[1] = {  xn, -yn, nearZ };
        corners[2] = {  xn,  yn, nearZ };
        corners[3] = { -xn,  yn, nearZ };
        corners[4] = { -xf, -yf, farZ  };
        corners[5] = {  xf, -yf, farZ  };
        corners[6] = {  xf,  yf, farZ  };
        corners[7] = { -xf,  yf, farZ  };

        // Transform to world space
        XMFLOAT3 worldCorners[8];
        XMVECTOR center = XMVectorZero();
        for (int i = 0; i < 8; ++i)
        {
            XMVECTOR v = XMVector3TransformCoord(XMLoadFloat3(&corners[i]), invView);
            XMStoreFloat3(&worldCorners[i], v);
            center = XMVectorAdd(center, v);
        }
        center = XMVectorScale(center, 1.0f / 8.0f);

        float radius = 0.0f;
        for (int i = 0; i < 8; ++i)
        {
            XMVECTOR delta = XMVectorSubtract(XMLoadFloat3(&worldCorners[i]), center);
            radius = (std::max)(radius, XMVectorGetX(XMVector3Length(delta)));
        }

        // LightDir points from the scene toward the sun; render shadows from that side.
        XMVECTOR eye = XMVectorAdd(center, XMVectorScale(dir, radius * 2.0f));
        XMMATRIX lightView = XMMatrixLookAtLH(eye, center, up);

        // Find tight ortho bounds in light space.
        auto computeBounds = [&](float& minX, float& maxX, float& minY, float& maxY,
                                 float& minZ, float& maxZ) {
            minX = minY = minZ = FLT_MAX;
            maxX = maxY = maxZ = -FLT_MAX;
            for (int i = 0; i < 8; ++i)
            {
                XMVECTOR lv = XMVector3TransformCoord(XMLoadFloat3(&worldCorners[i]), lightView);
                float x = XMVectorGetX(lv), y = XMVectorGetY(lv), z = XMVectorGetZ(lv);
                minX = (std::min)(minX, x); maxX = (std::max)(maxX, x);
                minY = (std::min)(minY, y); maxY = (std::max)(maxY, y);
                minZ = (std::min)(minZ, z); maxZ = (std::max)(maxZ, z);
            }
        };

        float minX, maxX, minY, maxY, minZ, maxZ;
        computeBounds(minX, maxX, minY, maxY, minZ, maxZ);

        const float fitWidth = maxX - minX;
        const float fitHeight = maxY - minY;
        if (fitWidth > 1e-6f && fitHeight > 1e-6f)
        {
            // Snap the cascade centre to the light-space texel grid. Without
            // this the map slides by sub-texel offsets as the camera moves,
            // which reads as shadow shimmer under TAA/FSR.
            const float texelX = fitWidth / static_cast<float>(m_resolution);
            const float texelY = fitHeight / static_cast<float>(m_resolution);
            const XMVECTOR axisRight = lightView.r[0];
            const XMVECTOR axisUp    = lightView.r[1];
            const float centreRight = XMVectorGetX(XMVector3Dot(center, axisRight));
            const float centreUp    = XMVectorGetX(XMVector3Dot(center, axisUp));
            const float snappedRight = roundf(centreRight / texelX) * texelX;
            const float snappedUp    = roundf(centreUp / texelY) * texelY;
            const XMVECTOR snappedCenter = XMVectorAdd(center,
                XMVectorAdd(XMVectorScale(axisRight, snappedRight - centreRight),
                            XMVectorScale(axisUp, snappedUp - centreUp)));
            const XMVECTOR snappedEye =
                XMVectorAdd(snappedCenter, XMVectorScale(dir, radius * 2.0f));
            lightView = XMMatrixLookAtLH(snappedEye, snappedCenter, up);
            computeBounds(minX, maxX, minY, maxY, minZ, maxZ);
        }

        // Extend toward the sun to catch casters before the camera frustum slice.
        float zRange = maxZ - minZ;
        minZ -= zRange * 2.0f;

        XMMATRIX lightProj = XMMatrixOrthographicOffCenterLH(
            minX, maxX, minY, maxY, minZ, maxZ);

        m_cascadeVP[c] = XMMatrixMultiply(lightView, lightProj);
        m_texelWorld[c] = (maxX - minX) / (float)m_resolution;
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
    cfg.opaqueRS = m_shadowRS.Get();
    cfg.cutoutRS = m_cutoutRS.Get();
    cfg.facing   = { m_toLight.x, m_toLight.y, m_toLight.z, 0.0f };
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

void CascadedShadowMap::BindForLitPass(ID3D11DeviceContext* ctx)
{
    // Update CSM cbuffer
    CSMCBData data = {};
    for (int i = 0; i < CSM_NUM_CASCADES; ++i)
        XMStoreFloat4x4(&data.cascadeVP[i], m_cascadeVP[i]);
    // Store view-space split distances (far plane of each cascade)
    for (int i = 0; i < CSM_NUM_CASCADES; ++i)
        data.splitDistances[i] = m_splits[i + 1];
    data.splitDistances[3] = 0.0f; // padding
    for (int i = 0; i < CSM_NUM_CASCADES; ++i)
        data.texelSizes[i] = m_texelWorld[i];
    data.texelSizes[3] = 0.0f; // padding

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
