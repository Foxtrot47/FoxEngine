#include "Engine/Input/KeyNames.h"
#include "Engine/Input/GamepadState.h"
#include "Engine/Input/Key.h"
#include <cctype>
#include <unordered_map>
#include <utility>

namespace SE {

namespace {

struct KeyTable
{
    std::vector<std::string> names;
    std::vector<std::string> axes;
    std::unordered_map<std::string, KeyCode> byLowerName;

    void Add(std::string name, KeyCode::Device device, uint16_t code)
    {
        std::string lower = name;
        for (char& c : lower)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        byLowerName.emplace(std::move(lower), KeyCode{ device, code });
        (device == KeyCode::Device::GamepadAxis ? axes : names).push_back(std::move(name));
    }
    void AddKey(std::string name, int code) { Add(std::move(name), KeyCode::Device::Keyboard, static_cast<uint16_t>(code)); }
    void Pad(std::string name, uint16_t mask) { Add("Gamepad." + std::move(name), KeyCode::Device::Gamepad, mask); }
    void Axis(std::string name, GamepadAxis axis) { Add("Gamepad." + std::move(name), KeyCode::Device::GamepadAxis, static_cast<uint16_t>(axis)); }
};

const KeyTable& Table()
{
    static const KeyTable table = [] {
        KeyTable t;
        for (char c = 'A'; c <= 'Z'; ++c) t.AddKey(std::string(1, c), c);
        for (char c = '0'; c <= '9'; ++c) t.AddKey(std::string(1, c), c);
        for (int i = 1; i <= 12; ++i) t.AddKey("F" + std::to_string(i), Key::F1 + i - 1);

        t.AddKey("Space", Key::Space);
        t.AddKey("Enter", Key::Enter);
        t.AddKey("Escape", Key::Escape);
        t.AddKey("Tab", Key::Tab);
        t.AddKey("Backspace", Key::Backspace);
        t.AddKey("Insert", Key::Insert);
        t.AddKey("Delete", Key::Delete);
        t.AddKey("Home", Key::Home);
        t.AddKey("End", Key::End);
        t.AddKey("PageUp", Key::PageUp);
        t.AddKey("PageDown", Key::PageDown);
        t.AddKey("Up", Key::Up);
        t.AddKey("Down", Key::Down);
        t.AddKey("Left", Key::Left);
        t.AddKey("Right", Key::Right);
        // Raw keyboard input reports the generic modifier codes for either side.
        t.AddKey("Shift", Key::Shift);
        t.AddKey("Ctrl", Key::Ctrl);
        t.AddKey("Alt", Key::Alt);
        t.AddKey("CapsLock", Key::CapsLock);

        t.AddKey("Backquote", Key::Backquote);
        t.AddKey("Minus", Key::Minus);
        t.AddKey("Equals", Key::Equals);
        t.AddKey("LeftBracket", Key::LeftBracket);
        t.AddKey("RightBracket", Key::RightBracket);
        t.AddKey("Backslash", Key::Backslash);
        t.AddKey("Semicolon", Key::Semicolon);
        t.AddKey("Quote", Key::Quote);
        t.AddKey("Comma", Key::Comma);
        t.AddKey("Period", Key::Period);
        t.AddKey("Slash", Key::Slash);

        for (int i = 0; i <= 9; ++i) t.AddKey("Numpad" + std::to_string(i), Key::Numpad0 + i);
        t.AddKey("NumpadAdd", Key::NumpadAdd);
        t.AddKey("NumpadSubtract", Key::NumpadSubtract);
        t.AddKey("NumpadMultiply", Key::NumpadMultiply);
        t.AddKey("NumpadDivide", Key::NumpadDivide);
        t.AddKey("NumpadDecimal", Key::NumpadDecimal);

        t.AddKey("MouseLeft", Key::MouseLeft);
        t.AddKey("MouseRight", Key::MouseRight);
        t.AddKey("MouseMiddle", Key::MouseMiddle);

        t.Pad("A", GamepadButton::A);
        t.Pad("B", GamepadButton::B);
        t.Pad("X", GamepadButton::X);
        t.Pad("Y", GamepadButton::Y);
        t.Pad("LeftShoulder", GamepadButton::LeftShoulder);
        t.Pad("RightShoulder", GamepadButton::RightShoulder);
        t.Pad("LeftThumb", GamepadButton::LeftThumb);
        t.Pad("RightThumb", GamepadButton::RightThumb);
        t.Pad("Start", GamepadButton::Start);
        t.Pad("Back", GamepadButton::Back);
        t.Pad("DpadUp", GamepadButton::DpadUp);
        t.Pad("DpadDown", GamepadButton::DpadDown);
        t.Pad("DpadLeft", GamepadButton::DpadLeft);
        t.Pad("DpadRight", GamepadButton::DpadRight);
        t.Axis("LeftX", GamepadAxis::LeftX);
        t.Axis("LeftY", GamepadAxis::LeftY);
        t.Axis("RightX", GamepadAxis::RightX);
        t.Axis("RightY", GamepadAxis::RightY);
        t.Axis("LeftTrigger", GamepadAxis::LeftTrigger);
        t.Axis("RightTrigger", GamepadAxis::RightTrigger);
        return t;
    }();
    return table;
}

} // namespace

bool ParseKeyName(std::string_view name, KeyCode& out)
{
    std::string lower(name);
    for (char& c : lower)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const auto& table = Table().byLowerName;
    const auto found = table.find(lower);
    if (found == table.end())
        return false;
    out = found->second;
    return true;
}

const std::vector<std::string>& AllKeyNames()
{
    return Table().names;
}

const std::vector<std::string>& AllAxisNames()
{
    return Table().axes;
}

std::string KeyName(const KeyCode& code)
{
    for (const auto* names : { &Table().names, &Table().axes })
        for (const std::string& name : *names)
        {
            KeyCode other;
            if (ParseKeyName(name, other) && other.device == code.device && other.code == code.code)
                return name;
        }
    return {};
}

} // namespace SE
