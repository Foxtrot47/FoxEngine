#pragma once
#include <string>
#include "Engine/Core/Window.h"
#include "Engine/Core/Logger.h"
#include "Engine/Core/Clock.h"
#include "Engine/Core/ImGuiLayer.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Renderer/ShaderLibrary.h"
#include "Engine/Input/InputManager.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/Audio/AudioDevice.h"

namespace SE {

class Engine
{
public:
    Engine() = default;
    // Releases the GPU device and the window. Members of a derived class are gone by then, so
    // nothing they hold can outlive the device.
    virtual ~Engine();

    bool Initialize(const WindowDesc& windowDesc = {});
    void Run();
    // Stops audio, input and ImGui; call it before destruction.
    void Shutdown();

    Window&              GetWindow()   { return m_window; }
    Clock&               GetClock()          { return m_clock; }
    const Clock&         GetClock()    const { return m_clock; }
    Renderer&            GetRenderer() { return m_renderer; }
    ImGuiLayer&          GetImGui()    { return m_imgui; }
    InputManager&        GetInput()          { return m_input; }
    const InputManager&  GetInput()    const { return m_input; }
    AssetManager&        GetAssets()         { return m_assets; }
    ShaderLibrary&       GetShaders()        { return m_shaders; }
    AudioDevice&         GetAudio()          { return m_audio; }

    // Leading part of the window title. The run loop appends frame timings
    // unless SetTitleStats(false) (published games keep a clean title).
    void SetTitleBase(const std::string& base);
    void SetTitleStats(bool enabled);

protected:
    virtual void OnUpdate() {}

    // Called after scene rendering, before ImGui. Default binds the swap-chain back buffer.
    // Override to insert post-process passes; must leave the back buffer bound when done.
    virtual void OnPostProcess() { m_renderer.BindBackBuffer(m_renderer.GetContext()); }

    // After ImGui has drawn into the back buffer, before Present (frame capture).
    virtual void OnPrePresent() {}

private:
    std::string m_titleBase = "FoxEngine";
    bool m_titleStats = true;
    Window        m_window;
    Clock         m_clock;
    Renderer      m_renderer;
    ImGuiLayer    m_imgui;
    InputManager  m_input;
    AssetManager  m_assets;
    ShaderLibrary m_shaders;
    AudioDevice   m_audio;
};

} // namespace SE
