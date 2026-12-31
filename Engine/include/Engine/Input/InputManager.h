#pragma once
#include <array>
#include <cstdint>
#include <string>
#include "Engine/Input/GamepadState.h"
#include "Engine/Input/Key.h"

struct SDL_Gamepad;
struct SDL_Window;
union SDL_Event;

namespace SE {

static constexpr uint32_t k_MaxGamepads = 4;

class InputManager
{
public:
    void Init(SDL_Window* window);
    void Shutdown();
    // Every event of the application window, before NewFrame's next reset.
    void HandleEvent(const SDL_Event& event);
    void NewFrame();   // call once per frame before OnUpdate — resets one-shot states

    // Keyboard and mouse buttons — Key codes (Key::Space, 'W', Key::MouseLeft)
    bool IsKeyDown    (int key) const;
    bool IsKeyPressed (int key) const;
    bool IsKeyReleased(int key) const;
    // Key-down events this frame, auto-repeat included (text editing).
    bool IsKeyTyped   (int key) const { return key >= 0 && key < 256 && m_keyTyped[key]; }
    // Characters typed this frame, UTF-8, without control characters. Only while text input is on.
    const std::string& GetTextInput() const { return m_text; }
    // Asks the system for text (and its input methods, which would get in the way of a game's keys).
    void SetTextInput(bool enabled);

    // Mouse — deltas accumulated since last NewFrame (raw motion while captured)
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

    bool HasFocus() const { return m_focused; }

    // Mouse-look capture: hides the cursor and holds it in place, so mouse deltas
    // stay unbounded. Released automatically when the window loses focus.
    void SetCursorCaptured(bool captured);
    bool IsCursorCaptured() const { return m_cursorCaptured; }
    // Agent-driven input (editor MCP). InjectKey takes a Key code (keys and
    // mouse buttons) and produces the same pressed/released edges as events.
    void InjectKey(int key, bool down);
    void InjectMouseDelta(int32_t dx, int32_t dy);
    // Client position reported by GetMouseX/Y until the real mouse moves.
    void InjectMousePosition(int32_t x, int32_t y);
    void InjectText(const std::string& utf8) { m_text += utf8; }
    // While enabled, cursor capture is tracked (IsCursorCaptured) but never
    // hides or holds the OS cursor.
    void SetVirtualCapture(bool enabled);

private:
    void PollGamepads();
    void ReleaseAllKeys();

    SDL_Window*  m_window = nullptr;
    SDL_Gamepad* m_pads[k_MaxGamepads] = {};
    bool    m_focused        = true;
    bool    m_cursorCaptured = false;
    bool    m_virtualCapture = false;

    bool    m_keyDown    [256] = {};
    bool    m_keyPressed [256] = {};
    bool    m_keyReleased[256] = {};
    bool    m_keyTyped   [256] = {};
    std::string m_text;
    bool    m_textInput = false;

    int32_t m_mouseDX     = 0;
    int32_t m_mouseDY     = 0;
    int32_t m_mouseWheel  = 0;
    int32_t m_mouseAbsX   = 0;
    int32_t m_mouseAbsY   = 0;
    // Motion events carry fractions of a pixel; the remainder moves to the next one.
    float   m_mouseFractionX = 0.0f;
    float   m_mouseFractionY = 0.0f;

    GamepadState m_gamepads[k_MaxGamepads];
    uint16_t     m_prevButtons[k_MaxGamepads] = {};
    uint32_t     m_activeGamepad = 0;
};

} // namespace SE
