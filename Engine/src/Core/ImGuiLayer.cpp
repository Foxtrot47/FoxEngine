#include "Engine/Core/ImGuiLayer.h"
#include "Engine/Core/Logger.h"
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_sdl3.h>

namespace SE {

bool ImGuiLayer::Init(SDL_Window* window, ID3D11Device* device, ID3D11DeviceContext* ctx)
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    ImGui::StyleColorsDark();

    if (!ImGui_ImplSDL3_InitForD3D(window))
    {
        SE_LOG_ERROR("ImGui SDL3 backend init failed");
        return false;
    }
    if (!ImGui_ImplDX11_Init(device, ctx))
    {
        SE_LOG_ERROR("ImGui DX11 backend init failed");
        return false;
    }

    SE_LOG_INFO("ImGui initialised (version %s)", IMGUI_VERSION);
    return true;
}

void ImGuiLayer::Shutdown()
{
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
}

void ImGuiLayer::BeginFrame(uint32_t width, uint32_t height)
{
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    if (io.DisplaySize.x <= 0.0f || io.DisplaySize.y <= 0.0f)
        io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    ImGui::NewFrame();
}

void ImGuiLayer::EndFrame()
{
    ImGui::Render();
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

void ImGuiLayer::HandleEvent(const SDL_Event& event)
{
    ImGui_ImplSDL3_ProcessEvent(&event);
}

} // namespace SE
