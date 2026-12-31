#include "Engine/Input/InputManager.h"
#include "Engine/Core/Logger.h"
#include <algorithm>
#include <cmath>
#include <vector>
#include <Xinput.h>
#pragma comment(lib, "xinput.lib")

namespace SE {

static InputManager* s_instance = nullptr;

bool InputManager::Init(HWND hwnd)
{
    s_instance = this;
    m_hwnd = hwnd;

    // Raw input for keyboard only — mouse messages stay available to every window hook.
    RAWINPUTDEVICE rid;
    rid.usUsagePage = 0x01; // HID_USAGE_PAGE_GENERIC
    rid.usUsage     = 0x06; // HID_USAGE_GENERIC_KEYBOARD
    rid.dwFlags     = 0;
    rid.hwndTarget  = hwnd;

    if (!RegisterRawInputDevices(&rid, 1, sizeof(RAWINPUTDEVICE)))
    {
        SE_LOG_ERROR("RegisterRawInputDevices (keyboard) failed: 0x%08X", GetLastError());
        return false;
    }

    SE_LOG_INFO("InputManager initialised");
    return true;
}

static float NormalizeStick(int16_t value, int16_t deadZone)
{
    if (value >  deadZone) return std::clamp(static_cast<float>(value - deadZone) / (32767.0f - deadZone), 0.0f, 1.0f);
    if (value < -deadZone) return std::clamp(static_cast<float>(value + deadZone) / (32767.0f - deadZone), -1.0f, 0.0f);
    return 0.0f;
}

static float NormalizeTrigger(uint8_t value)
{
    if (value <= XINPUT_GAMEPAD_TRIGGER_THRESHOLD) return 0.0f;
    return std::clamp(static_cast<float>(value - XINPUT_GAMEPAD_TRIGGER_THRESHOLD)
                    / (255.0f - XINPUT_GAMEPAD_TRIGGER_THRESHOLD), 0.0f, 1.0f);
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

        gs.leftX        = NormalizeStick(raw[i].leftX,  XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
        gs.leftY        = NormalizeStick(raw[i].leftY,  XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
        gs.rightX       = NormalizeStick(raw[i].rightX, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
        gs.rightY       = NormalizeStick(raw[i].rightY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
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

static bool IsWheel(uint32_t index)
{
    XINPUT_CAPABILITIES caps = {};
    return XInputGetCapabilities(index, 0, &caps) == ERROR_SUCCESS && caps.SubType == XINPUT_DEVSUBTYPE_WHEEL;
}

void InputManager::PollGamepads()
{
    std::array<GamepadRawInput, k_MaxGamepads> raw{};
    for (uint32_t i = 0; i < k_MaxGamepads; ++i)
    {
        XINPUT_STATE xs = {};
        if (XInputGetState(i, &xs) != ERROR_SUCCESS)
            continue;

        raw[i].connected    = true;
        raw[i].isWheel      = m_gamepads[i].connected ? m_gamepads[i].isWheel : IsWheel(i);
        raw[i].buttons      = xs.Gamepad.wButtons;
        raw[i].leftX        = xs.Gamepad.sThumbLX;
        raw[i].leftY        = xs.Gamepad.sThumbLY;
        raw[i].rightX       = xs.Gamepad.sThumbRX;
        raw[i].rightY       = xs.Gamepad.sThumbRY;
        raw[i].leftTrigger  = xs.Gamepad.bLeftTrigger;
        raw[i].rightTrigger = xs.Gamepad.bRightTrigger;
    }
    UpdateGamepads(raw);
}

void InputManager::NewFrame()
{
    memset(m_keyPressed,  0, sizeof(m_keyPressed));
    memset(m_keyReleased, 0, sizeof(m_keyReleased));
    memset(m_keyTyped,    0, sizeof(m_keyTyped));
    m_text.clear();
    m_mouseDX    = 0;
    m_mouseDY    = 0;
    m_mouseWheel = 0;
    PollGamepads();

    if (m_cursorCaptured && !m_virtualCapture)
    {
        // While captured the delta comes from the cursor itself: queued
        // WM_MOUSEMOVEs straddle the re-centre warp and can't be trusted.
        const RECT r = CaptureClientRect();
        POINT cursor;
        GetCursorPos(&cursor);
        ScreenToClient(m_hwnd, &cursor);
        m_mouseDX = cursor.x - (r.left + r.right) / 2;
        m_mouseDY = cursor.y - (r.top + r.bottom) / 2;
        RecentreCapturedCursor();
    }
}

RECT InputManager::CaptureClientRect() const
{
    if (m_captureRect.right > m_captureRect.left && m_captureRect.bottom > m_captureRect.top)
        return m_captureRect;
    RECT client = {};
    GetClientRect(m_hwnd, &client);
    return client;
}

void InputManager::RecentreCapturedCursor()
{
    const RECT r = CaptureClientRect();
    POINT centre = { (r.left + r.right) / 2, (r.top + r.bottom) / 2 };
    IgnoreMouseMoveAt(centre.x, centre.y);
    ClientToScreen(m_hwnd, &centre);
    SetCursorPos(centre.x, centre.y);

    POINT topLeft = { r.left, r.top };
    POINT bottomRight = { r.right, r.bottom };
    ClientToScreen(m_hwnd, &topLeft);
    ClientToScreen(m_hwnd, &bottomRight);
    const RECT clip = { topLeft.x, topLeft.y, bottomRight.x, bottomRight.y };
    ClipCursor(&clip);
}

void InputManager::SetCursorCaptured(bool captured)
{
    if (captured == m_cursorCaptured || !m_hwnd)
        return;
    if (m_virtualCapture)
    {
        m_cursorCaptured = captured;
        return;
    }
    m_cursorCaptured = captured;
    if (captured)
    {
        // ShowCursor keeps a display counter; one call per transition keeps it balanced.
        ShowCursor(FALSE);
        RecentreCapturedCursor();
    }
    else
    {
        ClipCursor(nullptr);
        ShowCursor(TRUE);
    }
}

void InputManager::InjectKey(int vk, bool down)
{
    if (vk < 1 || vk > 255)
        return;
    if (down  && !m_keyDown[vk]) m_keyPressed[vk] = m_keyTyped[vk] = true;
    if (!down &&  m_keyDown[vk]) m_keyReleased[vk] = true;
    m_keyDown[vk] = down;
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
    m_mouseHasPos = true;
}

void InputManager::SetVirtualCapture(bool enabled)
{
    if (enabled == m_virtualCapture)
        return;
    m_virtualCapture = enabled;
    if (enabled)
    {
        if (m_cursorCaptured)
        {
            ClipCursor(nullptr);
            ShowCursor(TRUE);
        }
    }
    else
    {
        m_cursorCaptured = false;
    }
}

void InputManager::ReleaseAllKeys()
{
    // Key-up messages never arrive while unfocused, so report the release now
    // instead of leaving keys stuck down.
    for (int vk = 0; vk < 256; ++vk)
    {
        if (m_keyDown[vk])
        {
            m_keyDown[vk] = false;
            m_keyReleased[vk] = true;
        }
    }
}

bool InputManager::IsKeyDown    (int vk) const { return vk >= 0 && vk < 256 && m_keyDown[vk];     }
bool InputManager::IsKeyPressed (int vk) const { return vk >= 0 && vk < 256 && m_keyPressed[vk];  }
bool InputManager::IsKeyReleased(int vk) const { return vk >= 0 && vk < 256 && m_keyReleased[vk]; }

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
    XINPUT_VIBRATION vib;
    vib.wLeftMotorSpeed  = static_cast<WORD>(leftMotor  * 65535.0f);
    vib.wRightMotorSpeed = static_cast<WORD>(rightMotor * 65535.0f);
    XInputSetState(index, &vib);
}

void InputManager::IgnoreMouseMoveAt(int32_t clientX, int32_t clientY)
{
    m_ignoreX       = clientX;
    m_ignoreY       = clientY;
    m_ignorePending = true;
}

LRESULT InputManager::WndProcHandler(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (!s_instance) return 0;
    InputManager& im = *s_instance;

    auto setButton = [&](int vk, bool down)
    {
        if (down  && !im.m_keyDown[vk]) im.m_keyPressed[vk]  = true;
        if (!down &&  im.m_keyDown[vk]) im.m_keyReleased[vk] = true;
        im.m_keyDown[vk] = down;
    };

    switch (msg)
    {
    // Captured while held, so a UI drag that leaves the window still ends.
    case WM_LBUTTONDOWN: setButton(VK_LBUTTON, true);  SetCapture(hwnd); break;
    case WM_LBUTTONUP:   setButton(VK_LBUTTON, false); if (GetCapture() == hwnd) ReleaseCapture(); break;
    case WM_RBUTTONDOWN: setButton(VK_RBUTTON, true);  break;
    case WM_RBUTTONUP:   setButton(VK_RBUTTON, false); break;
    case WM_MBUTTONDOWN: setButton(VK_MBUTTON, true);  break;
    case WM_MBUTTONUP:   setButton(VK_MBUTTON, false); break;

    case WM_KEYDOWN:
        if (wp < 256) im.m_keyTyped[wp] = true;
        break;

    case WM_CHAR:
    {
        const wchar_t c = static_cast<wchar_t>(wp);
        if (c >= 0xD800 && c < 0xDC00)
        {
            im.m_highSurrogate = c;
            break;
        }
        const bool pair = c >= 0xDC00 && c < 0xE000;
        if (c < 32 || c == 127 || (pair && im.m_highSurrogate == 0))
            break;
        const wchar_t wide[2] = { pair ? im.m_highSurrogate : c, c };
        im.m_highSurrogate = 0;
        char utf8[8];
        const int length = WideCharToMultiByte(CP_UTF8, 0, wide, pair ? 2 : 1, utf8, sizeof(utf8), nullptr, nullptr);
        im.m_text.append(utf8, static_cast<size_t>(length));
        break;
    }

    case WM_INPUT:
    {
        UINT size = 0;
        GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT,
                        nullptr, &size, sizeof(RAWINPUTHEADER));
        std::vector<BYTE> buf(size);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT,
                            buf.data(), &size, sizeof(RAWINPUTHEADER)) != size)
            break;

        const auto* raw = reinterpret_cast<const RAWINPUT*>(buf.data());
        if (raw->header.dwType != RIM_TYPEKEYBOARD) break;

        const RAWKEYBOARD& kb = raw->data.keyboard;
        uint32_t vk = kb.VKey;
        if (vk == 0 || vk >= 256) break;

        bool down = !(kb.Flags & RI_KEY_BREAK);
        if (down  && !im.m_keyDown[vk]) im.m_keyPressed[vk]  = true;
        if (!down &&  im.m_keyDown[vk]) im.m_keyReleased[vk] = true;
        im.m_keyDown[vk] = down;
        break;
    }

    case WM_MOUSEMOVE:
    {
        // Signed: positions outside the window are negative while captured.
        const int32_t x = static_cast<int16_t>(LOWORD(lp));
        const int32_t y = static_cast<int16_t>(HIWORD(lp));
        // Captured deltas are sampled in NewFrame, and the synthetic move
        // produced by SetCursorPos re-centering is discarded: only track the position.
        const bool synthetic = im.m_ignorePending && x == im.m_ignoreX && y == im.m_ignoreY;
        if (im.m_cursorCaptured || synthetic)
        {
            if (synthetic) im.m_ignorePending = false;
            im.m_mouseAbsX     = x;
            im.m_mouseAbsY     = y;
            im.m_mouseHasPos   = true;
            break;
        }
        if (im.m_mouseHasPos)
        {
            im.m_mouseDX += x - im.m_mouseAbsX;
            im.m_mouseDY += y - im.m_mouseAbsY;
        }
        im.m_mouseAbsX   = x;
        im.m_mouseAbsY   = y;
        im.m_mouseHasPos = true;
        break;
    }

    case WM_MOUSEWHEEL:
        im.m_mouseWheel += GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
        break;

    case WM_ACTIVATEAPP:
        if (wp) break;
        [[fallthrough]];
    case WM_KILLFOCUS:
        im.SetCursorCaptured(false);
        im.ReleaseAllKeys();
        break;
    }

    return 0;
}

} // namespace SE
