#include "Engine/Renderer/ContactShadows.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Core/HResult.h"

namespace SE {

using namespace DirectX;

bool ContactShadows::Init(Rhi::Device& device, ShaderLibrary& shaders)
{
    m_perm = shaders.Get("Engine/Shaders/ContactShadows.hlsl");
    if (!m_perm)
    {
        SE_LOG_ERROR("ContactShadows: failed to compile ContactShadows.hlsl");
        return false;
    }
    if (!m_cb.Create(device)) return false;
    if (!m_quad.Init(device, shaders)) return false;

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter   = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    SE_HR(D3D11(device)->CreateSamplerState(&sd, m_pointSampler.GetAddressOf()));

    // Multiplicative blend into HDR RT (avoids SRV/RTV hazard on hdrRT).
    D3D11_BLEND_DESC bd = {};
    bd.RenderTarget[0].BlendEnable           = TRUE;
    bd.RenderTarget[0].SrcBlend              = D3D11_BLEND_DEST_COLOR;
    bd.RenderTarget[0].DestBlend             = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ONE;
    bd.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    SE_HR(D3D11(device)->CreateBlendState(&bd, m_multiplyBlend.GetAddressOf()));

    return true;
}

void ContactShadows::Shutdown()
{
    m_multiplyBlend.Reset();
    m_pointSampler.Reset();
    m_perm = nullptr;
}

void ContactShadows::Apply(ID3D11DeviceContext* ctx,
                           RenderTarget& hdrRT,
                           ID3D11ShaderResourceView* depthSRV,
                           ID3D11ShaderResourceView* normalSRV,
                           XMMATRIX view,
                           XMMATRIX proj,
                           XMFLOAT3 lightDirWorld,
                           uint32_t frameIndex)
{
    if (!enabled || !m_perm || strength <= 0.001f)
        return;

    const XMVECTOR lWorld = XMVector3Normalize(XMLoadFloat3(&lightDirWorld));
    const XMVECTOR lView  = XMVector3Normalize(XMVector3TransformNormal(lWorld, view));
    const XMMATRIX invProj = XMMatrixInverse(nullptr, proj);

    ContactShadowCBData cb = {};
    XMStoreFloat4x4(&cb.proj, proj);
    XMStoreFloat4x4(&cb.invProj, invProj);
    XMStoreFloat3(&cb.lightDirView, lView);
    cb.rayLength  = rayLength;
    cb.screenSize = { static_cast<float>(hdrRT.GetWidth()), static_cast<float>(hdrRT.GetHeight()) };
    cb.thickness  = thickness;
    cb.strength   = strength;
    cb.fadeStart  = fadeStart;
    cb.fadeEnd    = fadeEnd;
    cb.stepCount  = static_cast<float>(steps < 4 ? 4 : steps);
    cb.frameIndex = static_cast<float>(frameIndex);
    m_cb.Update(ctx, cb);

    ID3D11RenderTargetView* rtv = hdrRT.GetRTV();
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = {};
    vp.Width    = static_cast<float>(hdrRT.GetWidth());
    vp.Height   = static_cast<float>(hdrRT.GetHeight());
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);

    const float blendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    ctx->OMSetBlendState(m_multiplyBlend.Get(), blendFactor, 0xFFFFFFFF);

    ID3D11ShaderResourceView* srvs[2] = { depthSRV, normalSRV };
    ctx->PSSetShaderResources(0, 2, srvs);
    ctx->PSSetSamplers(0, 1, m_pointSampler.GetAddressOf());
    m_cb.BindPS(ctx, 0);
    m_quad.Draw(ctx, m_perm);

    ID3D11ShaderResourceView* nullSRVs[2] = { nullptr, nullptr };
    ctx->PSSetShaderResources(0, 2, nullSRVs);
    ctx->OMSetBlendState(nullptr, blendFactor, 0xFFFFFFFF);
}

} // namespace SE
