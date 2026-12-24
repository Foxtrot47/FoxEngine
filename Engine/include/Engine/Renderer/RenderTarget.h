#pragma once
#include <cstdint>
#include "Engine/RHI/Rhi.h"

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
    // Fills the mips from mip 0 and leaves the texture in ShaderRead.
    void GenerateMips(Rhi::CommandList& commands);

    const Rhi::TexturePtr& GetTexture()      const { return m_color; }
    const Rhi::TexturePtr& GetDepthTexture() const { return m_depth; }
    uint32_t GetWidth()  const { return m_width; }
    uint32_t GetHeight() const { return m_height; }
    bool     IsValid()   const { return m_color != nullptr; }

private:
    Rhi::TexturePtr m_color;
    Rhi::TexturePtr m_depth;
    Rhi::State      m_colorState = Rhi::State::Undefined;
    Rhi::State      m_depthState = Rhi::State::Undefined;

    uint32_t m_width  = 0;
    uint32_t m_height = 0;
};

} // namespace SE
