#pragma once
#include <string>
#include "Engine/Core/Window.h"
#include "Engine/Core/Logger.h"
#include "Engine/Core/Clock.h"
#include "Engine/Renderer/Renderer.h"
#include "Engine/Input/InputManager.h"
#include "Engine/Assets/AssetManager.h"
#include "Engine/Audio/AudioDevice.h"
#include "Engine/UI/UiRenderer.h"

namespace SE {

class Engine
{
public:
    Engine() = default;
    // Releases the GPU device and the window. Members of a derived class are gone by then, so
    // nothing they hold can outlive the device.
    virtual ~Engine();

    bool Initialize(const WindowDesc& windowDesc = {});
    void Run(); // until the window closes or the GPU is lost (Rhi::Device::IsLost)
    // Stops audio, input and the game UI; call it before destruction.
    void Shutdown();

    Window&              GetWindow()   { return m_window; }
    Clock&               GetClock()          { return m_clock; }
    const Clock&         GetClock()    const { return m_clock; }
    Renderer&            GetRenderer() { return m_renderer; }
    UiRenderer&          GetUi()       { return m_ui; }
    InputManager&        GetInput()          { return m_input; }
    const InputManager&  GetInput()    const { return m_input; }
    AssetManager&        GetAssets()         { return m_assets; }
    AudioDevice&         GetAudio()          { return m_audio; }

    // Leading part of the window title. The run loop appends frame timings
    // unless SetTitleStats(false) (published games keep a clean title).
    void SetTitleBase(const std::string& base);
    void SetTitleStats(bool enabled);
    // Watch the shader files and rebuild pipelines whose sources change (on by default).
    void SetShaderHotReload(bool enabled) { m_shaderHotReload = enabled; }

protected:
    virtual void OnUpdate() {}

    // Every SDL event of the window, after the input manager has seen it.
    virtual void OnEvent(const SDL_Event&) {}

    // Called after scene rendering, for post-process passes and UI. The back buffer is
    // cleared, in State::RenderTarget, and must stay in it.
    virtual void OnPostProcess() {}

    // After everything has drawn into the back buffer, before Present (frame capture).
    virtual void OnPrePresent() {}

private:
    std::string m_titleBase = "FoxEngine";
    bool m_titleStats = true;
    bool m_shaderHotReload = true;
    Window        m_window;
    Clock         m_clock;
    Renderer      m_renderer;
    InputManager  m_input;
    AssetManager  m_assets;
    UiRenderer    m_ui;
    AudioDevice   m_audio;
};

} // namespace SE
