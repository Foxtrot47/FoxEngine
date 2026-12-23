#pragma once
#include <d3d11.h>
#include "Engine/RHI/Rhi.h"

namespace SE {

// The native device, for code not yet on the RHI. Every use is work left to do.
inline ID3D11Device* D3D11(Rhi::Device& device) { return static_cast<ID3D11Device*>(device.Native()); }

inline ID3D11Texture2D* D3D11(const Rhi::TexturePtr& texture)
{
    return texture ? static_cast<ID3D11Texture2D*>(texture->Native()) : nullptr;
}

// For native lit passes that read what RHI passes made.
inline ID3D11ShaderResourceView* D3D11(Rhi::Device& device, const Rhi::TextureView& view)
{
    return reinterpret_cast<ID3D11ShaderResourceView*>(device.ImGuiTexture(view));
}

// RHI passes between native ones: no native state leaks in, none of theirs out. Render
// targets are unbound, so native passes after it bind their own.
class RhiSection
{
public:
    explicit RhiSection(Rhi::Device& device) : m_commands(device.Commands())
    {
        static_cast<ID3D11DeviceContext*>(m_commands.Native())->OMSetRenderTargets(0, nullptr, nullptr);
        m_commands.InvalidateState();
    }
    ~RhiSection() { m_commands.InvalidateState(); }
    RhiSection(const RhiSection&) = delete;
    RhiSection& operator=(const RhiSection&) = delete;
private:
    Rhi::CommandList& m_commands;
};

} // namespace SE
