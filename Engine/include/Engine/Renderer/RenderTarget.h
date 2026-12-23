#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <cstdint>
#include "Engine/RHI/Rhi.h"

using Microsoft::WRL::ComPtr;

namespace SE {

// A colour target with an optional depth buffer. Remembers the state of both, so a pass
// only says which one it needs.
class RenderTarget
{
public:
    bool Init(Rhi::Device& device, uint32_t width, uint32_t height,
              Rhi::Format format = Rhi::Format::RGBA8_UNorm,
              bool withDepth = false, bool generateMips = false, bool withUAV = false);
    void Shutdown();

    // Records the barriers that bring the colour (every mip) or depth texture into `state`.
    void To(Rhi::CommandList& commands, Rhi::State state);
    void DepthTo(Rhi::CommandList& commands, Rhi::State state);
    // After code outside the RHI used the texture: the state it is in now.
    void Assume(Rhi::State state)      { m_colorState = state; }
    void AssumeDepth(Rhi::State state) { m_depthState = state; }
    // Fills the mips from mip 0 and leaves the texture in ShaderRead.
    void GenerateMips(Rhi::CommandList& commands);

    const Rhi::TexturePtr& GetTexture()      const { return m_color; }
    const Rhi::TexturePtr& GetDepthTexture() const { return m_depth; }
    uint32_t GetWidth()  const { return m_width; }
    uint32_t GetHeight() const { return m_height; }
    bool     IsValid()   const { return m_color != nullptr; }

    // --- For passes not yet on the RHI ---
    // Save current RTV/DSV/viewport, bind this target, optionally clear.
    void Begin(ID3D11DeviceContext* ctx, const float clearColor[4] = nullptr);
    // Restore the previously saved RTV/DSV/viewport.
    void End(ID3D11DeviceContext* ctx);
    void GenerateMips(ID3D11DeviceContext* ctx) const;

    ID3D11ShaderResourceView* GetSRV()      const { return m_srv.Get(); }
    ID3D11ShaderResourceView* GetDepthSRV() const { return m_depthSrv.Get(); }
    ID3D11RenderTargetView*   GetRTV()      const { return m_rtv.Get(); }
    ID3D11DepthStencilView*   GetDSV()      const { return m_dsv.Get(); }
    ID3D11DepthStencilView*   GetReadOnlyDSV() const { return m_dsvReadOnly.Get(); }

private:
    bool InitViews(Rhi::Device& device);

    Rhi::TexturePtr m_color;
    Rhi::TexturePtr m_depth;
    Rhi::State      m_colorState = Rhi::State::Undefined;
    Rhi::State      m_depthState = Rhi::State::Undefined;

    ComPtr<ID3D11RenderTargetView>   m_rtv;
    ComPtr<ID3D11ShaderResourceView> m_srv;
    ComPtr<ID3D11DepthStencilView>   m_dsv;
    ComPtr<ID3D11DepthStencilView>   m_dsvReadOnly;  // read-only DSV for simultaneous SRV binding
    ComPtr<ID3D11ShaderResourceView> m_depthSrv;

    uint32_t m_width  = 0;
    uint32_t m_height = 0;

    // State saved by Begin(), restored by End()
    ID3D11RenderTargetView*  m_savedRtv = nullptr;
    ID3D11DepthStencilView*  m_savedDsv = nullptr;
    D3D11_VIEWPORT           m_savedVP  = {};
};

} // namespace SE
