#include "Engine/Core/Window.h"
#include "Engine/Core/Logger.h"
#include "Engine/RHI/Rhi.h"
#include <SDL3/SDL.h>

namespace SE {

Window::~Window()
{
    Close();
}

bool Window::Open(const WindowDesc& desc)
{
    // Mouse-look follows the system pointer speed.
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, "1");
    const bool vulkan = Rhi::SelectedApi() == Rhi::Api::Vulkan;
    const bool offscreen = desc.offscreen && vulkan;
    bool ready = SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    if (!ready && offscreen) // no display server either
    {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
        ready = SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD);
    }
    if (!ready)
    {
        SE_LOG_ERROR("SDL_Init failed: %s", SDL_GetError());
        return false;
    }
    m_quitRequested = false;
    m_width  = desc.width;
    m_height = desc.height;
    m_window = SDL_CreateWindow(desc.title.c_str(), static_cast<int>(desc.width), static_cast<int>(desc.height),
                                offscreen ? SDL_WINDOW_HIDDEN : SDL_WINDOW_RESIZABLE | (vulkan ? SDL_WINDOW_VULKAN : 0));
    if (!m_window)
    {
        SE_LOG_ERROR("SDL_CreateWindow failed: %s", SDL_GetError());
        SDL_Quit();
        return false;
    }
    return true;
}

void Window::Close()
{
    if (!m_window)
        return;
    SDL_DestroyWindow(m_window);
    m_window = nullptr;
    SDL_Quit();
}

bool Window::PumpMessages()
{
    SDL_Event event;
    while (SDL_PollEvent(&event))
    {
        if (m_eventHook)
            m_eventHook(event);
        HandleEvent(event);
    }
    return !m_quitRequested;
}

void Window::HandleEvent(const SDL_Event& event)
{
    switch (event.type)
    {
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        // A minimized window reports no size; keep rendering at the last one.
        if (event.window.data1 > 0 && event.window.data2 > 0)
        {
            m_width     = static_cast<uint32_t>(event.window.data1);
            m_height    = static_cast<uint32_t>(event.window.data2);
            m_sizeDirty = true;
        }
        break;
    case SDL_EVENT_KEY_DOWN:
        if (event.key.key == SDLK_F11 && !event.key.repeat)
            ToggleFullscreen();
        break;
    // The last window closing also queues QUIT; both mean the same here.
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
    case SDL_EVENT_QUIT:
        if (m_interceptClose)
            m_closeRequested = true;
        else
            m_quitRequested = true;
        break;
    default:
        break;
    }
}

void Window::RequestClose()
{
    SDL_Event event = {};
    event.type = SDL_EVENT_QUIT;
    SDL_PushEvent(&event);
}

void Window::SetTitle(const std::string& title)
{
    SDL_SetWindowTitle(m_window, title.c_str());
}

void Window::ToggleFullscreen()
{
    if (SDL_SetWindowFullscreen(m_window, !m_isFullscreen))
        m_isFullscreen = !m_isFullscreen;
    else
        SE_LOG_WARN("Could not change fullscreen mode: %s", SDL_GetError());
}

bool Window::HasFocus() const
{
    return m_window && SDL_GetKeyboardFocus() == m_window;
}

} // namespace SE
