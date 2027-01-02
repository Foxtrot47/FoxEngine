#include "Engine/Renderer/Renderer.h"
#include "Engine/Core/Logger.h"

namespace SE {

bool Renderer::Initialize(SDL_Window* window, uint32_t width, uint32_t height, bool offscreen, bool rayTracing,
                          uint32_t gpuMemoryMb)
{
    Rhi::DeviceDesc desc;
    desc.offscreen = offscreen;
    desc.rayTracing = rayTracing;
    desc.memoryLimit = uint64_t(gpuMemoryMb) << 20;
    desc.window = window;
    desc.width  = width;
    desc.height = height;
    desc.cacheDirectory = "Cache/Shaders";
#ifdef SE_DEBUG
    desc.debug = true;
#endif
    m_rhi = Rhi::CreateDevice(desc);
    if (!m_rhi)
        return false;
    SE_LOG_INFO("Renderer: %s, %ux%u", m_rhi->AdapterName().c_str(), width, height);
    return true;
}

void Renderer::Resize(uint32_t width, uint32_t height)
{
    if (width == 0 || height == 0) return;

    m_rhi->Resize(width, height);
    SE_LOG_INFO("Renderer resized — %ux%u", width, height);
}

void Renderer::Shutdown()
{
    m_rhi.reset();
    SE_LOG_INFO("Renderer shut down");
}

bool Renderer::BeginFrame(float r, float g, float b, float a)
{
    if (!m_rhi->BeginFrame())
        return false;
    const Rhi::Barrier toTarget = { m_rhi->BackBuffer(), nullptr, Rhi::State::Undefined, Rhi::State::RenderTarget };
    m_rhi->Commands().Barriers(&toTarget, 1);

    Rhi::RenderPassDesc clear;
    clear.colors.Add({ m_rhi->BackBuffer(), Rhi::LoadOp::Clear, { r, g, b, a } });
    m_rhi->Commands().BeginRenderPass(clear);
    m_rhi->Commands().EndRenderPass();
    return true;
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
