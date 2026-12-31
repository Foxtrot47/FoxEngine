#pragma once
#include <cstdint>

struct SDL_Window;
union SDL_Event;

namespace SE::Rhi { class Device; }

namespace Editor {

class ImGuiLayer
{
public:
    bool Init(SDL_Window* window, SE::Rhi::Device& device);
    void Shutdown();
    // width/height: the swap-chain size, used while the window is minimized
    // (client rect 0x0) so ImGui keeps drawing into the back buffer.
    void BeginFrame(uint32_t width, uint32_t height);
    // Draws over the back buffer, which is in State::RenderTarget and stays there.
    void EndFrame();

    static void HandleEvent(const SDL_Event& event);

private:
    SE::Rhi::Device* m_device = nullptr;
};

} // namespace Editor
