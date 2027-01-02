#pragma once
#include <cstdint>
#include <memory>
#include "Engine/RHI/Rhi.h"

namespace SE {

class Renderer
{
public:
    // Every display-referred (post-tone-map) target has the swap chain's format,
    // Rhi::Device::BackBufferFormat, so one pipeline can draw to either;
    // ToneMap dithers at one k_displayMaxCode step. 8 bits on purpose: windowed SDR
    // desktop composition is 8-bit, so a 10-bit chain dithered at 1/1023 bands again
    // when DWM truncates it, while 8 bits dithered at 1/255 is band-free everywhere.
    static constexpr float k_displayMaxCode = 255.0f;

    bool Initialize(SDL_Window* window, uint32_t width, uint32_t height, bool offscreen, bool rayTracing,
                    uint32_t gpuMemoryMb);
    void Shutdown();

    // Clears the back buffer and leaves it in State::RenderTarget until Present. Call at the start
    // of each frame; false as Rhi::Device::BeginFrame.
    bool BeginFrame(float r, float g, float b, float a = 1.0f);

    // Just present the swap chain. Call after everything has drawn to the back buffer.
    void Present();

    // Rebuild the swap chain after a window resize.
    void Resize(uint32_t width, uint32_t height);

    Rhi::Device&         GetRhi() { return *m_rhi; }

private:
    std::unique_ptr<Rhi::Device> m_rhi;
};

} // namespace SE
