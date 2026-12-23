#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include <memory>
#include "Engine/RHI/Rhi.h"
#include "Engine/Renderer/RenderStateCache.h"

using Microsoft::WRL::ComPtr;

namespace SE {

class Renderer
{
public:
    // Format of the swap chain and every display-referred (post-tone-map) target;
    // ToneMap dithers at one k_displayMaxCode step. 8 bits on purpose: windowed SDR
    // desktop composition is 8-bit, so a 10-bit chain dithered at 1/1023 bands again
    // when DWM truncates it, while 8 bits dithered at 1/255 is band-free everywhere.
    static constexpr Rhi::Format k_displayFormat  = Rhi::Format::RGBA8_UNorm;
    static constexpr float       k_displayMaxCode = 255.0f;

    bool Initialize(SDL_Window* window, uint32_t width, uint32_t height);
    void Shutdown();

    // Clears and binds the swap-chain back buffer. Call at the start of each frame; when it
    // returns false there is nothing to draw to, so skip the frame.
    bool BeginFrame(float r, float g, float b, float a = 1.0f);

    // Bind the swap chain back-buffer RTV (no depth). Used for the final composite.
    void BindBackBuffer(ID3D11DeviceContext* ctx);

    // Just present the swap chain. Call after post-process + ImGui have drawn to back buffer.
    void Present();

    // Rebuild swap chain buffers and MSAA surfaces after a window resize.
    void Resize(uint32_t width, uint32_t height);

    Rhi::Device&         GetRhi() { return *m_rhi; }
    // For passes not yet on the RHI. They share the RHI's context, so whoever switches from one
    // to the other calls CommandList::InvalidateState.
    ID3D11Device*        GetDevice()  const { return static_cast<ID3D11Device*>(m_rhi->Native()); }
    ID3D11DeviceContext* GetContext() const { return static_cast<ID3D11DeviceContext*>(m_rhi->Commands().Native()); }
    // Swap-chain back buffer (k_displayFormat); valid only before Present.
    ID3D11Texture2D*     GetBackBuffer() const { return m_rhi->BackBuffer() ? static_cast<ID3D11Texture2D*>(m_rhi->BackBuffer()->Native()) : nullptr; }
    RenderStateCache&    GetStateCache()    { return m_stateCache; }

private:
    std::unique_ptr<Rhi::Device>   m_rhi;
    ComPtr<ID3D11RenderTargetView> m_rtv; // of the back buffer

    RenderStateCache m_stateCache;
};

} // namespace SE
