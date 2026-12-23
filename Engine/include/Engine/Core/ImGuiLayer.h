#pragma once
#include <d3d11.h>
#include <cstdint>

struct SDL_Window;
union SDL_Event;

namespace SE {

class ImGuiLayer
{
public:
    bool Init(SDL_Window* window, ID3D11Device* device, ID3D11DeviceContext* ctx);
    void Shutdown();
    // width/height: the swap-chain size, used while the window is minimized
    // (client rect 0x0) so ImGui keeps drawing into the back buffer.
    void BeginFrame(uint32_t width, uint32_t height);
    void EndFrame();

    static void HandleEvent(const SDL_Event& event);
};

} // namespace SE
