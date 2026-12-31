#include "Engine/Input/InputManager.h"
#include "Engine/Core/Logger.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <SDL3/SDL.h>

namespace SE {

namespace {

// XInput's recommended dead zones, which these raw ranges come from.
constexpr int16_t k_leftStickDeadZone  = 7849;
constexpr int16_t k_rightStickDeadZone = 8689;
constexpr uint8_t k_triggerThreshold   = 30;

// The Key code for a key event, 0 for keys the engine has no name for. Letters follow the
// keyboard layout; everything else goes by position, named as on a US keyboard.
int ToKey(const SDL_KeyboardEvent& event)
{
    if (event.key >= SDLK_A && event.key <= SDLK_Z)
        return static_cast<int>(event.key - SDLK_A + 'A');
    const SDL_Scancode code = event.scancode;
    // Only for layouts without Latin letters: AZERTY types a comma on the US M key.
    if (code >= SDL_SCANCODE_A && code <= SDL_SCANCODE_Z && event.key >= 0x80)
        return code - SDL_SCANCODE_A + 'A';
    if (code >= SDL_SCANCODE_1 && code <= SDL_SCANCODE_9)
        return code - SDL_SCANCODE_1 + '1';
    if (code >= SDL_SCANCODE_F1 && code <= SDL_SCANCODE_F12)
        return code - SDL_SCANCODE_F1 + Key::F1;
    if (code >= SDL_SCANCODE_KP_1 && code <= SDL_SCANCODE_KP_9)
        return code - SDL_SCANCODE_KP_1 + Key::Numpad1;
    switch (code)
    {
    case SDL_SCANCODE_0:            return '0';
    case SDL_SCANCODE_SPACE:        return Key::Space;
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER:     return Key::Enter;
    case SDL_SCANCODE_ESCAPE:       return Key::Escape;
    case SDL_SCANCODE_TAB:          return Key::Tab;
    case SDL_SCANCODE_BACKSPACE:    return Key::Backspace;
    case SDL_SCANCODE_INSERT:       return Key::Insert;
    case SDL_SCANCODE_DELETE:       return Key::Delete;
    case SDL_SCANCODE_HOME:         return Key::Home;
    case SDL_SCANCODE_END:          return Key::End;
    case SDL_SCANCODE_PAGEUP:       return Key::PageUp;
    case SDL_SCANCODE_PAGEDOWN:     return Key::PageDown;
    case SDL_SCANCODE_UP:           return Key::Up;
    case SDL_SCANCODE_DOWN:         return Key::Down;
    case SDL_SCANCODE_LEFT:         return Key::Left;
    case SDL_SCANCODE_RIGHT:        return Key::Right;
    case SDL_SCANCODE_LSHIFT:
    case SDL_SCANCODE_RSHIFT:       return Key::Shift;
    case SDL_SCANCODE_LCTRL:
    case SDL_SCANCODE_RCTRL:        return Key::Ctrl;
    case SDL_SCANCODE_LALT:
    case SDL_SCANCODE_RALT:         return Key::Alt;
    case SDL_SCANCODE_CAPSLOCK:     return Key::CapsLock;
    case SDL_SCANCODE_GRAVE:        return Key::Backquote;
    case SDL_SCANCODE_MINUS:        return Key::Minus;
    case SDL_SCANCODE_EQUALS:       return Key::Equals;
    case SDL_SCANCODE_LEFTBRACKET:  return Key::LeftBracket;
    case SDL_SCANCODE_RIGHTBRACKET: return Key::RightBracket;
    case SDL_SCANCODE_BACKSLASH:    return Key::Backslash;
    case SDL_SCANCODE_SEMICOLON:    return Key::Semicolon;
    case SDL_SCANCODE_APOSTROPHE:   return Key::Quote;
    case SDL_SCANCODE_COMMA:        return Key::Comma;
    case SDL_SCANCODE_PERIOD:       return Key::Period;
    case SDL_SCANCODE_SLASH:        return Key::Slash;
    case SDL_SCANCODE_KP_0:         return Key::Numpad0;
    case SDL_SCANCODE_KP_PLUS:      return Key::NumpadAdd;
    case SDL_SCANCODE_KP_MINUS:     return Key::NumpadSubtract;
    case SDL_SCANCODE_KP_MULTIPLY:  return Key::NumpadMultiply;
    case SDL_SCANCODE_KP_DIVIDE:    return Key::NumpadDivide;
    case SDL_SCANCODE_KP_PERIOD:    return Key::NumpadDecimal;
    default:                        return 0;
    }
}

int ToMouseKey(uint8_t button)
{
    return button == SDL_BUTTON_LEFT ? Key::MouseLeft : button == SDL_BUTTON_RIGHT ? Key::MouseRight
         : button == SDL_BUTTON_MIDDLE ? Key::MouseMiddle : 0;
}

} // namespace

void InputManager::Init(SDL_Window* window)
{
    m_window = window; // pads already connected arrive as events
}

void InputManager::Shutdown()
{
    SetCursorCaptured(false);
    for (SDL_Gamepad*& pad : m_pads)
    {
        SDL_CloseGamepad(pad);
        pad = nullptr;
    }
    m_window = nullptr;
}

static float NormalizeStick(int16_t value, int16_t deadZone)
{
    if (value >  deadZone) return std::clamp(static_cast<float>(value - deadZone) / (32767.0f - deadZone), 0.0f, 1.0f);
    if (value < -deadZone) return std::clamp(static_cast<float>(value + deadZone) / (32767.0f - deadZone), -1.0f, 0.0f);
    return 0.0f;
}

static float NormalizeTrigger(uint8_t value)
{
    if (value <= k_triggerThreshold) return 0.0f;
    return std::clamp(static_cast<float>(value - k_triggerThreshold)
                    / (255.0f - k_triggerThreshold), 0.0f, 1.0f);
}

static float MaxAxisMagnitude(const GamepadState& s)
{
    return (std::max)({
        std::fabs(s.leftX),
        std::fabs(s.leftY),
        std::fabs(s.rightX),
        std::fabs(s.rightY),
        s.leftTrigger,
        s.rightTrigger
    });
}

static float MaxAxisDelta(const GamepadState& a, const GamepadState& b)
{
    return (std::max)({
        std::fabs(a.leftX - b.leftX),
        std::fabs(a.leftY - b.leftY),
        std::fabs(a.rightX - b.rightX),
        std::fabs(a.rightY - b.rightY),
        std::fabs(a.leftTrigger - b.leftTrigger),
        std::fabs(a.rightTrigger - b.rightTrigger)
    });
}

void InputManager::UpdateGamepads(const std::array<GamepadRawInput, k_MaxGamepads>& raw)
{
    std::array<GamepadState, k_MaxGamepads> prevStates;
    for (uint32_t i = 0; i < k_MaxGamepads; ++i)
    {
        prevStates[i] = m_gamepads[i];
        GamepadState& gs = m_gamepads[i];

        if (!raw[i].connected)
        {
            gs = GamepadState{};
            m_prevButtons[i] = 0;
            continue;
        }

        gs.connected = true;
        gs.isWheel   = raw[i].isWheel;

        const uint16_t cur  = raw[i].buttons;
        const uint16_t prev = m_prevButtons[i];
        gs.buttonsHeld     = cur;
        gs.buttonsPressed  = cur & ~prev;
        gs.buttonsReleased = prev & ~cur;
        m_prevButtons[i]   = cur;

        gs.leftX        = NormalizeStick(raw[i].leftX,  k_leftStickDeadZone);
        gs.leftY        = NormalizeStick(raw[i].leftY,  k_leftStickDeadZone);
        gs.rightX       = NormalizeStick(raw[i].rightX, k_rightStickDeadZone);
        gs.rightY       = NormalizeStick(raw[i].rightY, k_rightStickDeadZone);
        gs.leftTrigger  = NormalizeTrigger(raw[i].leftTrigger);
        gs.rightTrigger = NormalizeTrigger(raw[i].rightTrigger);
    }

    if (!m_gamepads[m_activeGamepad].connected)
    {
        m_activeGamepad = 0;
        for (uint32_t i = 0; i < k_MaxGamepads; ++i)
        {
            if (m_gamepads[i].connected)
            {
                m_activeGamepad = i;
                break;
            }
        }
    }

    // Switch to another pad when it receives deliberate button or axis input,
    // ignoring tiny static stick drift on idle pads.
    constexpr float k_axisSwitchThreshold = 0.15f;
    constexpr float k_axisMoveThreshold   = 0.10f;
    constexpr float k_axisDeltaThreshold  = 0.08f;

    auto hasSignificantInput = [&](const GamepadState& s) {
        return s.connected && (s.buttonsHeld != 0 || MaxAxisMagnitude(s) >= k_axisSwitchThreshold);
    };

    const bool activeBusy = hasSignificantInput(m_gamepads[m_activeGamepad]);

    for (uint32_t i = 0; i < k_MaxGamepads; ++i)
    {
        if (i == m_activeGamepad || !m_gamepads[i].connected)
            continue;

        const GamepadState& cur  = m_gamepads[i];
        const GamepadState& prev = prevStates[i];
        const float curMax  = MaxAxisMagnitude(cur);
        const float prevMax = MaxAxisMagnitude(prev);
        const float delta   = MaxAxisDelta(cur, prev);

        const bool buttonTriggered = cur.buttonsPressed != 0;
        const bool axisCrossed     = curMax >= k_axisSwitchThreshold && prevMax < k_axisSwitchThreshold;
        const bool axisMoved       = curMax >= k_axisMoveThreshold && delta >= k_axisDeltaThreshold;
        const bool tookOverIdle    = !activeBusy && hasSignificantInput(cur);

        if (buttonTriggered || axisCrossed || axisMoved || tookOverIdle)
        {
            m_activeGamepad = i;
            break;
        }
    }
}

void InputManager::PollGamepads()
{
    static constexpr std::pair<SDL_GamepadButton, uint16_t> k_buttons[] = {
        { SDL_GAMEPAD_BUTTON_DPAD_UP, GamepadButton::DpadUp },
        { SDL_GAMEPAD_BUTTON_DPAD_DOWN, GamepadButton::DpadDown },
        { SDL_GAMEPAD_BUTTON_DPAD_LEFT, GamepadButton::DpadLeft },
        { SDL_GAMEPAD_BUTTON_DPAD_RIGHT, GamepadButton::DpadRight },
        { SDL_GAMEPAD_BUTTON_START, GamepadButton::Start },
        { SDL_GAMEPAD_BUTTON_BACK, GamepadButton::Back },
        { SDL_GAMEPAD_BUTTON_LEFT_STICK, GamepadButton::LeftThumb },
        { SDL_GAMEPAD_BUTTON_RIGHT_STICK, GamepadButton::RightThumb },
        { SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, GamepadButton::LeftShoulder },
        { SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, GamepadButton::RightShoulder },
        { SDL_GAMEPAD_BUTTON_SOUTH, GamepadButton::A },
        { SDL_GAMEPAD_BUTTON_EAST, GamepadButton::B },
        { SDL_GAMEPAD_BUTTON_WEST, GamepadButton::X },
        { SDL_GAMEPAD_BUTTON_NORTH, GamepadButton::Y },
    };
    SDL_UpdateGamepads(); // else they are as the last frame's events left them
    std::array<GamepadRawInput, k_MaxGamepads> raw{};
    for (uint32_t i = 0; i < k_MaxGamepads; ++i)
    {
        SDL_Gamepad* pad = m_pads[i];
        if (!pad)
            continue;
        raw[i].connected = true;
        raw[i].isWheel   = SDL_GetJoystickType(SDL_GetGamepadJoystick(pad)) == SDL_JOYSTICK_TYPE_WHEEL;
        for (const auto& [button, mask] : k_buttons)
            if (SDL_GetGamepadButton(pad, button))
                raw[i].buttons |= mask;
        // SDL sticks point down; ~y is -1 - y, which cannot overflow.
        raw[i].leftX  = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX);
        raw[i].leftY  = static_cast<int16_t>(~SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY));
        raw[i].rightX = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX);
        raw[i].rightY = static_cast<int16_t>(~SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY));
        raw[i].leftTrigger  = static_cast<uint8_t>(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) >> 7);
        raw[i].rightTrigger = static_cast<uint8_t>(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) >> 7);
    }
    UpdateGamepads(raw);
}

void InputManager::NewFrame()
{
    std::memset(m_keyPressed,  0, sizeof(m_keyPressed));
    std::memset(m_keyReleased, 0, sizeof(m_keyReleased));
    std::memset(m_keyTyped,    0, sizeof(m_keyTyped));
    m_text.clear();
    m_mouseDX    = 0;
    m_mouseDY    = 0;
    m_mouseWheel = 0;
    PollGamepads();
}

void InputManager::SetCursorCaptured(bool captured)
{
    if (captured == m_cursorCaptured)
        return;
    m_cursorCaptured = captured;
    if (!m_virtualCapture && m_window)
        SDL_SetWindowRelativeMouseMode(m_window, captured);
}

void InputManager::InjectKey(int key, bool down)
{
    if (key < 1 || key > 255)
        return;
    if (down  && !m_keyDown[key]) m_keyPressed[key] = m_keyTyped[key] = true;
    if (!down &&  m_keyDown[key]) m_keyReleased[key] = true;
    m_keyDown[key] = down;
}

void InputManager::InjectMouseDelta(int32_t dx, int32_t dy)
{
    m_mouseDX += dx;
    m_mouseDY += dy;
}

void InputManager::InjectMousePosition(int32_t x, int32_t y)
{
    m_mouseAbsX = x;
    m_mouseAbsY = y;
}

void InputManager::SetTextInput(bool enabled)
{
    if (enabled == m_textInput || !m_window)
        return;
    m_textInput = enabled;
    if (enabled)
        SDL_StartTextInput(m_window);
    else
        SDL_StopTextInput(m_window);
}

void InputManager::SetVirtualCapture(bool enabled)
{
    if (enabled == m_virtualCapture)
        return;
    if (m_cursorCaptured && m_window)
        SDL_SetWindowRelativeMouseMode(m_window, false);
    m_virtualCapture = enabled;
    if (!enabled)
        m_cursorCaptured = false;
}

void InputManager::ReleaseAllKeys()
{
    // Key-up events never arrive while unfocused, so report the release now
    // instead of leaving keys stuck down.
    for (int key = 0; key < 256; ++key)
    {
        if (m_keyDown[key])
        {
            m_keyDown[key] = false;
            m_keyReleased[key] = true;
        }
    }
}

bool InputManager::IsKeyDown    (int key) const { return key >= 0 && key < 256 && m_keyDown[key];     }
bool InputManager::IsKeyPressed (int key) const { return key >= 0 && key < 256 && m_keyPressed[key];  }
bool InputManager::IsKeyReleased(int key) const { return key >= 0 && key < 256 && m_keyReleased[key]; }

const GamepadState& InputManager::GetGamepad(uint32_t index) const
{
    static const GamepadState k_disconnected{};
    return (index < k_MaxGamepads) ? m_gamepads[index] : k_disconnected;
}

const GamepadState& InputManager::GetActiveGamepad() const
{
    return GetGamepad(m_activeGamepad);
}

void InputManager::SetRumble(uint32_t index, float leftMotor, float rightMotor)
{
    if (index >= k_MaxGamepads || !m_gamepads[index].connected) return;
    // Until the next call; SDL stops after about a minute at most.
    SDL_RumbleGamepad(m_pads[index], static_cast<uint16_t>(leftMotor * 65535.0f),
                      static_cast<uint16_t>(rightMotor * 65535.0f), 0xFFFF);
}

void InputManager::HandleEvent(const SDL_Event& event)
{
    switch (event.type)
    {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
    {
        const int key = ToKey(event.key);
        InjectKey(key, event.key.down);
        if (key > 0 && event.key.down)
            m_keyTyped[key] = true; // repeats too
        break;
    }
    case SDL_EVENT_TEXT_INPUT:
        m_text += event.text.text;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        InjectKey(ToMouseKey(event.button.button), event.button.down);
        break;
    case SDL_EVENT_MOUSE_MOTION:
    {
        if (!m_cursorCaptured)
        {
            m_mouseAbsX = static_cast<int32_t>(event.motion.x);
            m_mouseAbsY = static_cast<int32_t>(event.motion.y);
        }
        else if (m_virtualCapture)
            break; // the user's mouse must not turn a view that an agent controls
        const float x = m_mouseFractionX + event.motion.xrel;
        const float y = m_mouseFractionY + event.motion.yrel;
        m_mouseDX += static_cast<int32_t>(x);
        m_mouseDY += static_cast<int32_t>(y);
        m_mouseFractionX = x - std::trunc(x);
        m_mouseFractionY = y - std::trunc(y);
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        m_mouseWheel += event.wheel.integer_y;
        break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
        m_focused = true;
        break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
        m_focused = false;
        SetCursorCaptured(false);
        ReleaseAllKeys();
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        for (SDL_Gamepad*& pad : m_pads)
            if (!pad)
            {
                pad = SDL_OpenGamepad(event.gdevice.which);
                break;
            }
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        for (SDL_Gamepad*& pad : m_pads)
            if (pad && SDL_GetGamepadID(pad) == event.gdevice.which)
            {
                SDL_CloseGamepad(pad);
                pad = nullptr;
            }
        break;
    default:
        break;
    }
}

} // namespace SE
