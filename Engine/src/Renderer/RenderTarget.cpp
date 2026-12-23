#include "Engine/Renderer/RenderTarget.h"
#include "Engine/RHI/D3D11Interop.h"
#include "Engine/Core/Logger.h"

namespace SE {

bool RenderTarget::Init(Rhi::Device& device, uint32_t width, uint32_t height,
                         DXGI_FORMAT format, bool withDepth, bool depthReadable,
                         bool generateMips, bool withUAV)
{
    m_width  = width;
    m_height = height;

    if (!InitColor(device, format, generateMips, withUAV)) return false;
    if (withDepth && !InitDepth(device, depthReadable)) return false;

    SE_LOG_INFO("RenderTarget initialised — %ux%u, format=%u, depth=%s%s",
        width, height, (unsigned)format, withDepth ? "yes" : "no",
        depthReadable ? " (readable)" : "");
    return true;
}

bool RenderTarget::InitColor(Rhi::Device& device, DXGI_FORMAT format,
                             bool generateMips, bool withUAV)
{
    D3D11_TEXTURE2D_DESC td = {};
    td.Width            = m_width;
    td.Height           = m_height;
    td.MipLevels        = generateMips ? 0 : 1;
    td.ArraySize        = 1;
    td.Format           = format;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE
                          | (withUAV ? D3D11_BIND_UNORDERED_ACCESS : 0u);
    td.MiscFlags        = generateMips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;

    HRESULT hr = D3D11(device)->CreateTexture2D(&td, nullptr, m_tex.GetAddressOf());
    if (FAILED(hr)) { SE_LOG_ERROR("RenderTarget: CreateTexture2D failed (0x%08X)", hr); return false; }

    hr = D3D11(device)->CreateRenderTargetView(m_tex.Get(), nullptr, m_rtv.GetAddressOf());
    if (FAILED(hr)) { SE_LOG_ERROR("RenderTarget: CreateRTV failed (0x%08X)", hr); return false; }

    hr = D3D11(device)->CreateShaderResourceView(m_tex.Get(), nullptr, m_srv.GetAddressOf());
    if (FAILED(hr)) { SE_LOG_ERROR("RenderTarget: CreateSRV failed (0x%08X)", hr); return false; }
    return true;
}

bool RenderTarget::InitDepth(Rhi::Device& device, bool depthReadable)
{
    D3D11_TEXTURE2D_DESC dd = {};
    dd.Width            = m_width;
    dd.Height           = m_height;
    dd.MipLevels        = 1;
    dd.ArraySize        = 1;
    dd.SampleDesc.Count = 1;
    dd.Usage            = D3D11_USAGE_DEFAULT;

    if (depthReadable)
    {
        // Use typeless format so we can create both DSV and SRV views.
        dd.Format    = DXGI_FORMAT_R32_TYPELESS;
        dd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    }
    else
    {
        dd.Format    = DXGI_FORMAT_D24_UNORM_S8_UINT;
        dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    }

    HRESULT hr = D3D11(device)->CreateTexture2D(&dd, nullptr, m_depthTex.GetAddressOf());
    if (FAILED(hr)) { SE_LOG_ERROR("RenderTarget: depth CreateTexture2D failed (0x%08X)", hr); return false; }

    D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc = {};
    dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    dsvDesc.Format        = depthReadable ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_D24_UNORM_S8_UINT;
    hr = D3D11(device)->CreateDepthStencilView(m_depthTex.Get(), &dsvDesc, m_dsv.GetAddressOf());
    if (FAILED(hr)) { SE_LOG_ERROR("RenderTarget: CreateDSV failed (0x%08X)", hr); return false; }

    return !depthReadable || InitReadableDepthViews(device, dsvDesc);
}

bool RenderTarget::InitReadableDepthViews(Rhi::Device& device,
                                          const D3D11_DEPTH_STENCIL_VIEW_DESC& dsvDesc)
{
    // Create a read-only DSV so depth can be bound as SRV simultaneously
    D3D11_DEPTH_STENCIL_VIEW_DESC roDesc = dsvDesc;
    roDesc.Flags = D3D11_DSV_READ_ONLY_DEPTH;
    HRESULT hr = D3D11(device)->CreateDepthStencilView(m_depthTex.Get(), &roDesc, m_dsvReadOnly.GetAddressOf());
    if (FAILED(hr)) { SE_LOG_ERROR("RenderTarget: CreateReadOnlyDSV failed (0x%08X)", hr); return false; }

    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format                    = DXGI_FORMAT_R32_FLOAT;
    srvDesc.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels       = 1;
    srvDesc.Texture2D.MostDetailedMip = 0;
    hr = D3D11(device)->CreateShaderResourceView(m_depthTex.Get(), &srvDesc, m_depthSrv.GetAddressOf());
    if (FAILED(hr)) { SE_LOG_ERROR("RenderTarget: depth CreateSRV failed (0x%08X)", hr); return false; }
    return true;
}

void RenderTarget::Shutdown()
{
    m_depthSrv.Reset();
    m_dsv.Reset();
    m_depthTex.Reset();
    m_srv.Reset();
    m_rtv.Reset();
    m_tex.Reset();
    m_width = m_height = 0;
}

void RenderTarget::Begin(ID3D11DeviceContext* ctx, const float clearColor[4])
{
    // Save current state
    UINT numVP = 1;
    ctx->RSGetViewports(&numVP, &m_savedVP);
    ctx->OMGetRenderTargets(1, &m_savedRtv, &m_savedDsv);

    // Bind our target
    ID3D11RenderTargetView* rtv = m_rtv.Get();
    ctx->OMSetRenderTargets(1, &rtv, m_dsv.Get());

    if (clearColor)
        ctx->ClearRenderTargetView(m_rtv.Get(), clearColor);
    if (m_dsv)
        ctx->ClearDepthStencilView(m_dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);

    D3D11_VIEWPORT vp = {};
    vp.Width    = static_cast<float>(m_width);
    vp.Height   = static_cast<float>(m_height);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
}

void RenderTarget::End(ID3D11DeviceContext* ctx)
{
    // Restore previous state
    ctx->OMSetRenderTargets(1, &m_savedRtv, m_savedDsv);
    ctx->RSSetViewports(1, &m_savedVP);

    // Release the refs OMGetRenderTargets gave us
    if (m_savedRtv) { m_savedRtv->Release(); m_savedRtv = nullptr; }
    if (m_savedDsv) { m_savedDsv->Release(); m_savedDsv = nullptr; }
}

void RenderTarget::BindPS(ID3D11DeviceContext* ctx, UINT slot) const
{
    ID3D11ShaderResourceView* srv = m_srv.Get();
    ctx->PSSetShaderResources(slot, 1, &srv);
}

void RenderTarget::UnbindPS(ID3D11DeviceContext* ctx, UINT slot) const
{
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(slot, 1, &none);
}

void RenderTarget::BindDepthPS(ID3D11DeviceContext* ctx, UINT slot) const
{
    ID3D11ShaderResourceView* srv = m_depthSrv.Get();
    ctx->PSSetShaderResources(slot, 1, &srv);
}

void RenderTarget::UnbindDepthPS(ID3D11DeviceContext* ctx, UINT slot) const
{
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(slot, 1, &none);
}

void RenderTarget::GenerateMips(ID3D11DeviceContext* ctx) const
{
    if (ctx && m_srv)
        ctx->GenerateMips(m_srv.Get());
}

} // namespace SE
