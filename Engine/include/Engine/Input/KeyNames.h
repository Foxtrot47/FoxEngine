#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace SE {

// One named input source: a Key code (keyboard keys and mouse
// buttons, as InputManager reports them), a GamepadButton mask or a GamepadAxis.
struct KeyCode
{
    // GamepadAxis: code is a GamepadAxis, analog.
    enum class Device : uint8_t { Keyboard, Gamepad, GamepadAxis };
    Device   device = Device::Keyboard;
    uint16_t code   = 0;
};

// Parses a name such as "W", "Space", "MouseRight", "Gamepad.Start" or "Gamepad.LeftX".
// Matching ignores case; AllKeyNames() and AllAxisNames() list the canonical spellings.
bool ParseKeyName(std::string_view name, KeyCode& out);

// Every canonical key name in a stable order (docs, validation, stubs).
const std::vector<std::string>& AllKeyNames();
// Sticks (-1..1, up and right positive) and triggers (0..1); only actions bind them.
const std::vector<std::string>& AllAxisNames();
// The canonical name of a parsed code.
std::string KeyName(const KeyCode& code);

} // namespace SE
