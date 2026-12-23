#include "Engine/Renderer/RenderTarget.h"
#include "Engine/Core/Logger.h"
#include "Engine/RHI/D3D11Interop.h"
#include <algorithm>

namespace SE {

bool RenderTarget::Init(Rhi::Device& device, uint32_t width, uint32_t height, Rhi::Format format, bool withDepth,
                        bool generateMips, bool withUAV)
{
    using Rhi::Usage;
    Shutdown();
    m_width  = width;
    m_height = height;

    Rhi::TextureDesc desc;
    desc.width  = width;
    desc.height = height;
    desc.format = format;
    desc.usage  = Usage::RenderTarget | Usage::ShaderRead | Usage::CopySource | Usage::CopyDest |
                  (withUAV ? Usage::Storage : Usage::None);
    desc.name   = "render target";
    for (uint32_t size = (std::max)(width, height); generateMips && size > 1; size /= 2)
        ++desc.mipLevels;
    m_color = device.CreateTexture(desc);
    if (m_color && withDepth)
    {
        desc.format    = Rhi::Format::D32_Float;
        desc.usage     = Usage::DepthStencil | Usage::ShaderRead | Usage::CopySource;
        desc.mipLevels = 1;
        desc.name      = "depth";
        m_depth = device.CreateTexture(desc);
    }
    if (!m_color || (withDepth && !m_depth) || !InitViews(device))
    {
        SE_LOG_ERROR("RenderTarget: creating a %ux%u target failed", width, height);
        Shutdown();
        return false;
    }
    SE_LOG_INFO("RenderTarget initialised — %ux%u, format=%u, depth=%s", width, height, static_cast<unsigned>(format),
                withDepth ? "yes" : "no");
    return true;
}

bool RenderTarget::InitViews(Rhi::Device& device)
{
    ID3D11Device* native = D3D11(device);
    auto* color = static_cast<ID3D11Texture2D*>(m_color->Native());
    // The RHI picks typeless formats where it needs several views, so the views name theirs.
    m_srv = reinterpret_cast<ID3D11ShaderResourceView*>(device.ImGuiTexture(m_color));
    D3D11_SHADER_RESOURCE_VIEW_DESC srv = {};
    if (!m_srv) return false;
    m_srv->GetDesc(&srv);
    D3D11_RENDER_TARGET_VIEW_DESC rtv = {};
    rtv.Format        = srv.Format;
    rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    if (FAILED(native->CreateRenderTargetView(color, &rtv, &m_rtv))) return false;
    if (!m_depth) return true;

    auto* depth = static_cast<ID3D11Texture2D*>(m_depth->Native());
    m_depthSrv = reinterpret_cast<ID3D11ShaderResourceView*>(device.ImGuiTexture(m_depth));
    if (!m_depthSrv) return false;
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv = {};
    dsv.Format        = DXGI_FORMAT_D32_FLOAT;
    dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    if (FAILED(native->CreateDepthStencilView(depth, &dsv, &m_dsv))) return false;
    dsv.Flags = D3D11_DSV_READ_ONLY_DEPTH;
    return SUCCEEDED(native->CreateDepthStencilView(depth, &dsv, &m_dsvReadOnly));
}

void RenderTarget::Shutdown()
{
    m_depthSrv.Reset();
    m_dsvReadOnly.Reset();
    m_dsv.Reset();
    m_srv.Reset();
    m_rtv.Reset();
    m_depth.reset();
    m_color.reset();
    m_colorState = m_depthState = Rhi::State::Undefined;
    m_width = m_height = 0;
}

namespace {

void Transition(Rhi::CommandList& commands, Rhi::Texture* texture, Rhi::State& current, Rhi::State next)
{
    using Rhi::State;
    // Reads can follow reads; every write is ordered after what came before.
    const bool read = next == State::ShaderRead || next == State::DepthRead || next == State::CopySource;
    if (!texture || (current == next && read))
        return;
    if (read && current == State::Undefined)
        SE_LOG_ERROR("RenderTarget: '%s' is read before anything wrote it", texture->Desc().name.c_str());
    const Rhi::Barrier barrier = { texture, nullptr, current, next };
    commands.Barriers(&barrier, 1);
    current = next;
}

} // namespace

void RenderTarget::To(Rhi::CommandList& commands, Rhi::State state)
{
    Transition(commands, m_color.get(), m_colorState, state);
}

void RenderTarget::DepthTo(Rhi::CommandList& commands, Rhi::State state)
{
    Transition(commands, m_depth.get(), m_depthState, state);
}

void RenderTarget::AfterNative(Rhi::CommandList& commands)
{
    for (Rhi::Texture* texture : { m_color.get(), m_depth.get() })
    {
        if (!texture)
            continue;
        const Rhi::Barrier barrier = { texture, nullptr, Rhi::State::Undefined, Rhi::State::ShaderRead };
        commands.Barriers(&barrier, 1);
    }
    m_colorState = m_depthState = Rhi::State::ShaderRead;
}

void RenderTarget::GenerateMips(Rhi::CommandList& commands)
{
    if (!m_color)
        return;
    commands.GenerateMips(*m_color, m_colorState);
    m_colorState = Rhi::State::ShaderRead;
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
        ctx->ClearDepthStencilView(m_dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);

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

void RenderTarget::GenerateMips(ID3D11DeviceContext* ctx) const
{
    if (ctx && m_srv)
        ctx->GenerateMips(m_srv.Get());
}

} // namespace SE
