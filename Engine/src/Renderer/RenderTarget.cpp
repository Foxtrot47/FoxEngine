#include "Engine/Renderer/RenderTarget.h"
#include "Engine/Core/Logger.h"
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
    if (!m_color || (withDepth && !m_depth))
    {
        SE_LOG_ERROR("RenderTarget: creating a %ux%u target failed", width, height);
        Shutdown();
        return false;
    }
    SE_LOG_INFO("RenderTarget initialised — %ux%u, format=%u, depth=%s", width, height, static_cast<unsigned>(format),
                withDepth ? "yes" : "no");
    return true;
}

void RenderTarget::Shutdown()
{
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

void RenderTarget::GenerateMips(Rhi::CommandList& commands)
{
    if (!m_color)
        return;
    commands.GenerateMips(*m_color, m_colorState);
    m_colorState = Rhi::State::ShaderRead;
}

} // namespace SE
