#pragma once
#include <windows.h>
#include <array>
#include <cstdint>
#include <string>
#include "Engine/Input/GamepadState.h"

namespace SE {

static constexpr uint32_t k_MaxGamepads = 4;

class InputManager
{
public:
    bool Init(HWND hwnd);
    void NewFrame();   // call once per frame before OnUpdate — resets one-shot states

    // Keyboard — use Win32 virtual-key codes (VK_W, 'A', VK_SPACE, etc.)
    bool IsKeyDown    (int vk) const;
    bool IsKeyPressed (int vk) const;
    bool IsKeyReleased(int vk) const;
    // Key-down messages this frame, auto-repeat included (text editing).
    bool IsKeyTyped   (int vk) const { return vk >= 0 && vk < 256 && m_keyTyped[vk]; }
    // Characters typed this frame, UTF-8, without control characters.
    const std::string& GetTextInput() const { return m_text; }

    // Mouse — deltas accumulated since last NewFrame (WM_MOUSEMOVE based)
    int32_t GetMouseDeltaX()    const { return m_mouseDX; }
    int32_t GetMouseDeltaY()    const { return m_mouseDY; }
    int32_t GetMouseWheelDelta()const { return m_mouseWheel; }
    int32_t GetMouseX()         const { return m_mouseAbsX; }
    int32_t GetMouseY()         const { return m_mouseAbsY; }

    // Gamepad — index 0-3; always safe to call even if not connected
    const GamepadState& GetGamepad(uint32_t index = 0) const;
    const GamepadState& GetActiveGamepad() const;
    uint32_t GetActiveGamepadIndex() const { return m_activeGamepad; }
    void UpdateGamepads(const std::array<GamepadRawInput, k_MaxGamepads>& raw);
    void SetRumble(uint32_t index, float leftMotor, float rightMotor);

    // Call before SetCursorPos so the resulting WM_MOUSEMOVE doesn't count as input delta.
    void IgnoreMouseMoveAt(int32_t clientX, int32_t clientY);

    // Mouse-look capture: hides the cursor, confines it to the capture rect
    // and re-centres it every NewFrame, so mouse deltas stay unbounded.
    // Released automatically when the window loses focus.
    void SetCursorCaptured(bool captured);
    bool IsCursorCaptured() const { return m_cursorCaptured; }
    // Client-space rect the captured cursor is confined to (the editor passes
    // its viewport image). An empty rect means the whole client area.
    void SetCaptureRect(const RECT& clientRect) { m_captureRect = clientRect; }

    // Agent-driven input (editor MCP). InjectKey takes a Win32 VK (keys and
    // mouse buttons) and produces the same pressed/released edges as messages.
    void InjectKey(int vk, bool down);
    void InjectMouseDelta(int32_t dx, int32_t dy);
    // Client position reported by GetMouseX/Y until the real mouse moves.
    void InjectMousePosition(int32_t x, int32_t y);
    void InjectText(const std::string& utf8) { m_text += utf8; }
    // While enabled, cursor capture is tracked (IsCursorCaptured) but never
    // hides, clips or warps the OS cursor, and NewFrame takes no delta from it.
    void SetVirtualCapture(bool enabled);

    // Passed to Window::SetInputHook
    static LRESULT WndProcHandler(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

private:
    void PollGamepads();
    RECT CaptureClientRect() const;
    void RecentreCapturedCursor();
    void ReleaseAllKeys();

    HWND    m_hwnd = nullptr;
    bool    m_cursorCaptured = false;
    bool    m_virtualCapture = false;
    RECT    m_captureRect    = {};

    bool    m_keyDown    [256] = {};
    bool    m_keyPressed [256] = {};
    bool    m_keyReleased[256] = {};
    bool    m_keyTyped   [256] = {};
    std::string m_text;
    wchar_t m_highSurrogate = 0;

    int32_t m_mouseDX     = 0;
    int32_t m_mouseDY     = 0;
    int32_t m_mouseWheel  = 0;
    int32_t m_mouseAbsX   = 0;
    int32_t m_mouseAbsY   = 0;
    bool    m_mouseHasPos = false;

    bool    m_ignorePending = false;
    int32_t m_ignoreX       = 0;
    int32_t m_ignoreY       = 0;

    GamepadState m_gamepads[k_MaxGamepads];
    uint16_t     m_prevButtons[k_MaxGamepads] = {};
    uint32_t     m_activeGamepad = 0;
};

} // namespace SE
