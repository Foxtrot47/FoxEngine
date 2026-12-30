#include "Engine/Core/Engine.h"
#include <chrono>
#include <cstdio>
#include <thread>
#include <SDL3/SDL_events.h>

namespace SE {

bool Engine::Initialize(const WindowDesc& windowDesc)
{
    Logger::Get().Initialize("FoxEngine.log");
    m_clock.Initialize();

    if (!m_window.Open(windowDesc))
    {
        SE_LOG_FATAL("Failed to open window");
        return false;
    }

    if (!m_renderer.Initialize(m_window.GetSDL(), m_window.GetWidth(), m_window.GetHeight(), windowDesc.offscreen,
                               windowDesc.rayTracing))
    {
        SE_LOG_FATAL("Failed to initialise renderer");
        return false;
    }

    m_assets.Init(m_renderer.GetRhi());

    if (!m_imgui.Init(m_window.GetSDL(), m_renderer.GetRhi()))
    {
        SE_LOG_FATAL("Failed to initialise ImGui");
        return false;
    }

    m_input.Init(m_window.GetSDL());
    m_window.SetEventHook([this](const SDL_Event& event) {
        m_input.HandleEvent(event);
        // While captured the cursor stands still, so ImGui must not see it move.
        if (event.type != SDL_EVENT_MOUSE_MOTION || !m_input.IsCursorCaptured())
            ImGuiLayer::HandleEvent(event);
    });

    m_audio.Init(); // optional: without an output device the game runs silent

    SE_LOG_INFO("Engine initialised — %ux%u", windowDesc.width, windowDesc.height);
    return true;
}

void Engine::Run()
{
    SE_LOG_INFO("Entering main loop");

    float fpsTimer = 0.0f;

    while (true)
    {
        // Clear one-shot input states before pumping new messages.
        m_input.NewFrame();
        if (!m_window.PumpMessages()) break;

        if (m_window.IsSizeDirty())
        {
            m_renderer.Resize(m_window.GetWidth(), m_window.GetHeight());
            m_window.ClearSizeDirty();
        }

        m_clock.Tick();
        if (m_shaderHotReload)
            m_renderer.GetRhi().PollShaderReload(m_clock.GetDeltaTime());

        if (!m_renderer.BeginFrame(0.1f, 0.15f, 0.25f))
        {
            if (m_renderer.GetRhi().IsLost())
            {
                SE_LOG_FATAL("The graphics device is lost");
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        m_imgui.BeginFrame(m_window.GetWidth(), m_window.GetHeight());
        OnUpdate();
        const bool quit = m_window.IsQuitRequested();
        if (!quit)
            OnPostProcess();
        m_imgui.EndFrame();
        if (!quit)
            OnPrePresent();
        m_renderer.Present(); // also when quitting: a begun frame must end
        if (quit) break;

        fpsTimer += m_clock.GetDeltaTime();
        if (fpsTimer >= 1.0f)
        {
            if (m_titleStats)
            {
                char stats[64];
                std::snprintf(stats, sizeof(stats), "  |  %.1f fps  |  %.2f ms", m_clock.GetFPS(),
                              m_clock.GetDeltaTime() * 1000.0f);
                m_window.SetTitle(m_titleBase + stats);
            }
            fpsTimer = 0.0f;
        }
    }

    SE_LOG_INFO("Exiting main loop — %llu frames, %.2fs total",
                static_cast<unsigned long long>(m_clock.GetFrameCount()), m_clock.GetTotalTime());
}

void Engine::SetTitleBase(const std::string& base)
{
    m_titleBase = base;
    // With stats on, the run loop shows the new base within a second.
    if (!m_titleStats && m_window.IsOpen())
        m_window.SetTitle(m_titleBase);
}

void Engine::SetTitleStats(bool enabled)
{
    m_titleStats = enabled;
    if (m_window.IsOpen())
        m_window.SetTitle(m_titleBase);
}

void Engine::Shutdown()
{
    m_audio.Shutdown();
    m_window.SetEventHook(nullptr);
    m_input.Shutdown();
    m_imgui.Shutdown();
}

Engine::~Engine()
{
    m_assets = AssetManager{};
    m_renderer.Shutdown();
    m_window.Close();
    Logger::Get().Shutdown();
}

} // namespace SE
