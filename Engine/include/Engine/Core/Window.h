#pragma once
#include <cstdint>
#include <functional>
#include <string>

struct SDL_Window;
union SDL_Event;

namespace SE {

struct WindowDesc
{
    std::string title  = "FoxEngine";
    uint32_t    width  = 1280;
    uint32_t    height = 720;
    // Draws into an image instead of the window, which stays hidden: for captures, which then
    // need no monitor.
    bool        offscreen = false;
    bool        rayTracing = true; // false: as on a GPU without it, for captures
    uint32_t    gpuMemoryMb = 0;   // Rhi::DeviceDesc::memoryLimit
};

// The application window (SDL3). Also owns SDL's video and gamepad subsystems.
class Window
{
public:
    Window() = default;
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    bool Open(const WindowDesc& desc);
    void Close();

    // Handles pending events. Returns false once the window was asked to close.
    bool PumpMessages();

    // Sees every event before the window does.
    void SetEventHook(std::function<void(const SDL_Event&)> hook) { m_eventHook = std::move(hook); }

    // Same as the user clicking the close button; handled by the next PumpMessages.
    void RequestClose();
    // When enabled, a close request is latched for ConsumeCloseRequest() instead of
    // ending the run loop, so the app can confirm first (unsaved changes).
    void SetCloseInterception(bool enabled) { m_interceptClose = enabled; }
    bool ConsumeCloseRequest()
    {
        const bool requested = m_closeRequested;
        m_closeRequested = false;
        return requested;
    }

    void SetTitle(const std::string& title);
    // Borderless desktop fullscreen; also bound to F11.
    void ToggleFullscreen();

    SDL_Window* GetSDL()          const { return m_window; }
    uint32_t    GetWidth()        const { return m_width; }
    uint32_t    GetHeight()       const { return m_height; }
    bool        IsOpen()          const { return m_window != nullptr; }
    bool        HasFocus()        const;
    bool        IsQuitRequested() const { return m_quitRequested; }
    bool        IsFullscreen()    const { return m_isFullscreen; }

    bool        IsSizeDirty()     const { return m_sizeDirty; }
    void        ClearSizeDirty()        { m_sizeDirty = false; }

private:
    void HandleEvent(const SDL_Event& event);

    SDL_Window* m_window = nullptr;
    uint32_t    m_width  = 0;
    uint32_t    m_height = 0;
    std::function<void(const SDL_Event&)> m_eventHook;

    bool m_isFullscreen   = false;
    bool m_sizeDirty      = false;
    bool m_quitRequested  = false;
    bool m_interceptClose = false;
    bool m_closeRequested = false;
};

} // namespace SE
