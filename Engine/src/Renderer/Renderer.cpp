#include "Engine/Renderer/Renderer.h"
#include "Engine/Core/Logger.h"
#include <dxgi1_2.h>

namespace SE {

bool Renderer::Initialize(HWND hwnd, uint32_t width, uint32_t height)
{
    D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    D3D_FEATURE_LEVEL achievedLevel = {};

    UINT flags = 0;
#ifdef SE_DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        flags, featureLevels, ARRAYSIZE(featureLevels),
        D3D11_SDK_VERSION, &m_device, &achievedLevel, &m_context);

#ifdef SE_DEBUG
    if (FAILED(hr))
    {
        SE_LOG_WARN("D3D11 debug layer unavailable — retrying without it");
        flags &= ~D3D11_CREATE_DEVICE_DEBUG;
        hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            flags, featureLevels, ARRAYSIZE(featureLevels),
            D3D11_SDK_VERSION, &m_device, &achievedLevel, &m_context);
    }
#endif

    if (FAILED(hr))
    {
        SE_LOG_ERROR("D3D11CreateDevice failed: 0x%08X", hr);
        return false;
    }

    // Flip-model swap chain: DXGI owns the presentation queue (no per-frame blit) and the
    // window can take the independent-flip path when it is fullscreen and unoccluded.
    // A third buffer decouples the CPU from composition instead of blocking on the second.
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width                 = width;
    sd.Height                = height;
    sd.Format                = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count      = 1;
    sd.SampleDesc.Quality    = 0;
    sd.BufferUsage           = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount           = 3;
    sd.Scaling               = DXGI_SCALING_STRETCH;
    sd.SwapEffect            = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode             = DXGI_ALPHA_MODE_UNSPECIFIED;
    sd.Flags                 = 0;

    ComPtr<IDXGISwapChain1> swapChain;
    hr = m_device.As(&dxgiDevice);
    if (SUCCEEDED(hr)) hr = dxgiDevice->GetAdapter(&adapter);
    if (SUCCEEDED(hr)) hr = adapter->GetParent(IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr))
        hr = factory->CreateSwapChainForHwnd(m_device.Get(), hwnd, &sd, nullptr, nullptr, &swapChain);
    if (SUCCEEDED(hr)) hr = swapChain.As(&m_swapChain);
    if (FAILED(hr))
    {
        SE_LOG_ERROR("Flip-model swap chain creation failed: 0x%08X", hr);
        return false;
    }
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

    m_stateCache.Init(m_device.Get());
    CreateSurfaces();
    BindBackBuffer(m_context.Get());

    SE_LOG_INFO("D3D11 device created — feature level 0x%04X, %ux%u",
                static_cast<unsigned>(achievedLevel), width, height);
    return true;
}

void Renderer::CreateSurfaces()
{
    SE_HR(m_swapChain->GetBuffer(0, IID_PPV_ARGS(&m_backBuffer)));
    SE_HR(m_device->CreateRenderTargetView(m_backBuffer.Get(), nullptr, &m_rtv));
}

void Renderer::ReleaseSurfaces()
{
    m_context->OMSetRenderTargets(0, nullptr, nullptr);
    m_rtv.Reset();
    m_backBuffer.Reset();
}

void Renderer::Resize(uint32_t width, uint32_t height)
{
    if (width == 0 || height == 0) return;

    ReleaseSurfaces();
    SE_HR(m_swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0));
    CreateSurfaces();
    BindBackBuffer(m_context.Get());

    SE_LOG_INFO("Renderer resized — %ux%u", width, height);
}

void Renderer::Shutdown()
{
    ReleaseSurfaces();
    m_stateCache.Clear();
    m_swapChain.Reset();
    m_context.Reset();
    m_device.Reset();
    SE_LOG_INFO("Renderer shut down");
}

void Renderer::BeginFrame(float r, float g, float b, float a)
{
    float color[4] = { r, g, b, a };
    m_context->ClearRenderTargetView(m_rtv.Get(), color);
    BindBackBuffer(m_context.Get());
    m_context->OMSetDepthStencilState(nullptr, 0);
}

void Renderer::BindBackBuffer(ID3D11DeviceContext* ctx)
{
    ID3D11RenderTargetView* rtv = m_rtv.Get();
    ctx->OMSetRenderTargets(1, &rtv, nullptr);

    D3D11_TEXTURE2D_DESC desc;
    m_backBuffer->GetDesc(&desc);
    D3D11_VIEWPORT vp = {};
    vp.Width    = static_cast<float>(desc.Width);
    vp.Height   = static_cast<float>(desc.Height);
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
}

void Renderer::Present()
{
    m_swapChain->Present(1, 0);
}

} // namespace SE
