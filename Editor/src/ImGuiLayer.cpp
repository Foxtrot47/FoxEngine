#include "ImGuiLayer.h"
#include "Engine/Core/Logger.h"
#include "Engine/RHI/Rhi.h"
#include <imgui.h>
#include <imgui_impl_sdl3.h>

namespace Editor {

namespace Rhi = SE::Rhi;

bool ImGuiLayer::Init(SDL_Window* window, Rhi::Device& device)
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    ImGui::StyleColorsDark();

    if (!ImGui_ImplSDL3_InitForVulkan(window))
    {
        SE_LOG_ERROR("ImGui SDL3 backend init failed");
        ImGui::DestroyContext();
        return false;
    }
    if (!device.InitImGui(ImGui::GetCurrentContext()))
    {
        SE_LOG_ERROR("ImGui renderer init failed");
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        return false;
    }
    m_device = &device;

    SE_LOG_INFO("ImGui initialised (version %s)", IMGUI_VERSION);
    return true;
}

void ImGuiLayer::Shutdown()
{
    if (!m_device) // Init failed or never ran
        return;
    m_device->ShutdownImGui();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    m_device = nullptr;
}

void ImGuiLayer::BeginFrame(uint32_t width, uint32_t height)
{
    m_device->BeginImGuiFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    if (io.DisplaySize.x <= 0.0f || io.DisplaySize.y <= 0.0f)
        io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    ImGui::NewFrame();
}

void ImGuiLayer::EndFrame()
{
    ImGui::Render();

    using Rhi::State;
    Rhi::CommandList& commands = m_device->Commands();
    const Rhi::Barrier afterScene = { m_device->BackBuffer(), nullptr, State::RenderTarget, State::RenderTarget };
    commands.Barriers(&afterScene, 1);
    Rhi::RenderPassDesc pass;
    pass.colors.Add({ m_device->BackBuffer() });
    commands.BeginRenderPass(pass);
    m_device->DrawImGui();
    commands.EndRenderPass();
}

void ImGuiLayer::HandleEvent(const SDL_Event& event)
{
    ImGui_ImplSDL3_ProcessEvent(&event);
}

} // namespace Editor
