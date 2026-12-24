#include "Engine/Renderer/Renderer.h"
#include "Engine/Core/HResult.h"

namespace SE {

bool Renderer::Initialize(SDL_Window* window, uint32_t width, uint32_t height)
{
    Rhi::DeviceDesc desc;
    desc.window = window;
    desc.width  = width;
    desc.height = height;
#ifdef SE_DEBUG
    desc.debug = true;
#endif
    m_rhi = Rhi::CreateD3D11Device(desc);
    if (!m_rhi)
        return false;
    m_stateCache.Init(*m_rhi);
    BindBackBuffer(GetContext());
    SE_LOG_INFO("Renderer: D3D11 on %s, %ux%u", m_rhi->AdapterName().c_str(), width, height);
    return true;
}

void Renderer::Resize(uint32_t width, uint32_t height)
{
    if (width == 0 || height == 0) return;

    m_rtv.Reset(); // the swap chain cannot resize while anything holds its buffers
    m_rhi->Resize(width, height);
    SE_LOG_INFO("Renderer resized — %ux%u", width, height);
}

void Renderer::Shutdown()
{
    m_rtv.Reset();
    m_stateCache.Clear();
    m_rhi.reset();
    SE_LOG_INFO("Renderer shut down");
}

bool Renderer::BeginFrame(float r, float g, float b, float a)
{
    if (!m_rhi->BeginFrame())
        return false;
    const Rhi::Barrier toTarget = { m_rhi->BackBuffer(), nullptr, Rhi::State::Undefined, Rhi::State::RenderTarget };
    m_rhi->Commands().Barriers(&toTarget, 1);

    ID3D11DeviceContext* ctx = GetContext();
    BindBackBuffer(ctx);
    const float color[4] = { r, g, b, a };
    ctx->ClearRenderTargetView(m_rtv.Get(), color);
    m_rhi->Commands().InvalidateState(); // the native binding above
    return true;
}

void Renderer::BindBackBuffer(ID3D11DeviceContext* ctx)
{
    if (!m_rhi->BackBuffer())
        return;
    if (!m_rtv)
        SE_HR(GetDevice()->CreateRenderTargetView(GetBackBuffer(), nullptr, &m_rtv));
    ID3D11RenderTargetView* rtv = m_rtv.Get();
    ctx->OMSetRenderTargets(1, &rtv, nullptr);

    const Rhi::TextureDesc& desc = m_rhi->BackBuffer()->Desc();
    D3D11_VIEWPORT vp = {};
    vp.Width    = static_cast<float>(desc.width);
    vp.Height   = static_cast<float>(desc.height);
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
}

void Renderer::Present()
{
    const Rhi::Barrier toPresent = { m_rhi->BackBuffer(), nullptr, Rhi::State::RenderTarget, Rhi::State::Present };
    m_rhi->Commands().Barriers(&toPresent, 1);
    m_rhi->EndFrame();
#ifdef SE_DEBUG
    m_rhi->ValidationMessages(); // logs what the debug layer and the state checks found
#endif
}

} // namespace SE
