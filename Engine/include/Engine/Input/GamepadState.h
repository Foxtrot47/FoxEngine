#pragma once
#include <cstdint>

namespace SE {

// Button masks (the XInput values) — use these with IsButtonDown/Pressed/Released.
namespace GamepadButton {
    inline constexpr uint16_t DpadUp        = 0x0001;
    inline constexpr uint16_t DpadDown      = 0x0002;
    inline constexpr uint16_t DpadLeft      = 0x0004;
    inline constexpr uint16_t DpadRight     = 0x0008;
    inline constexpr uint16_t Start         = 0x0010;
    inline constexpr uint16_t Back          = 0x0020;
    inline constexpr uint16_t LeftThumb     = 0x0040;
    inline constexpr uint16_t RightThumb    = 0x0080;
    inline constexpr uint16_t LeftShoulder  = 0x0100;
    inline constexpr uint16_t RightShoulder = 0x0200;
    inline constexpr uint16_t A             = 0x1000;
    inline constexpr uint16_t B             = 0x2000;
    inline constexpr uint16_t X             = 0x4000;
    inline constexpr uint16_t Y             = 0x8000;
}

enum class GamepadAxis : uint16_t { LeftX, LeftY, RightX, RightY, LeftTrigger, RightTrigger };

struct GamepadRawInput
{
    bool     connected    = false;
    bool     isWheel      = false; // steering wheel; leftX is its rotation
    uint16_t buttons      = 0;
    int16_t  leftX        = 0;
    int16_t  leftY        = 0;
    int16_t  rightX       = 0;
    int16_t  rightY       = 0;
    uint8_t  leftTrigger  = 0;
    uint8_t  rightTrigger = 0;
};

struct GamepadState
{
    bool connected = false;
    bool isWheel   = false; // steering wheel; leftX is its rotation

    float leftX  = 0.0f;   // [-1, 1] with dead zone applied
    float leftY  = 0.0f;
    float rightX = 0.0f;
    float rightY = 0.0f;
    float leftTrigger  = 0.0f;  // [0, 1]
    float rightTrigger = 0.0f;

    float GetAxis(GamepadAxis axis) const
    {
        switch (axis)
        {
        case GamepadAxis::LeftX:       return leftX;
        case GamepadAxis::LeftY:       return leftY;
        case GamepadAxis::RightX:      return rightX;
        case GamepadAxis::RightY:      return rightY;
        case GamepadAxis::LeftTrigger: return leftTrigger;
        default:                       return rightTrigger;
        }
    }
    bool IsButtonDown    (uint16_t mask) const { return connected && (buttonsHeld     & mask) != 0; }
    bool IsButtonPressed (uint16_t mask) const { return connected && (buttonsPressed  & mask) != 0; }
    bool IsButtonReleased(uint16_t mask) const { return connected && (buttonsReleased & mask) != 0; }

    uint16_t buttonsHeld     = 0;
    uint16_t buttonsPressed  = 0;
    uint16_t buttonsReleased = 0;
};

} // namespace SE
