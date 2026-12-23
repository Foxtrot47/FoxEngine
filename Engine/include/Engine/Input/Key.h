#pragma once
#include <cstdint>

namespace SE {

// Keyboard and mouse button codes. The values are Win32 virtual-key codes; letters and
// digits are their ASCII characters.
namespace Key {
    inline constexpr uint16_t MouseLeft      = 0x01;
    inline constexpr uint16_t MouseRight     = 0x02;
    inline constexpr uint16_t MouseMiddle    = 0x04;
    inline constexpr uint16_t Backspace      = 0x08;
    inline constexpr uint16_t Tab            = 0x09;
    inline constexpr uint16_t Enter          = 0x0D;
    inline constexpr uint16_t Shift          = 0x10;
    inline constexpr uint16_t Ctrl           = 0x11;
    inline constexpr uint16_t Alt            = 0x12;
    inline constexpr uint16_t CapsLock       = 0x14;
    inline constexpr uint16_t Escape         = 0x1B;
    inline constexpr uint16_t Space          = 0x20;
    inline constexpr uint16_t PageUp         = 0x21;
    inline constexpr uint16_t PageDown       = 0x22;
    inline constexpr uint16_t End            = 0x23;
    inline constexpr uint16_t Home           = 0x24;
    inline constexpr uint16_t Left           = 0x25;
    inline constexpr uint16_t Up             = 0x26;
    inline constexpr uint16_t Right          = 0x27;
    inline constexpr uint16_t Down           = 0x28;
    inline constexpr uint16_t Insert         = 0x2D;
    inline constexpr uint16_t Delete         = 0x2E;
    inline constexpr uint16_t Numpad0       = 0x60;
    inline constexpr uint16_t Numpad1       = 0x61;
    inline constexpr uint16_t Numpad2       = 0x62;
    inline constexpr uint16_t Numpad3       = 0x63;
    inline constexpr uint16_t Numpad4       = 0x64;
    inline constexpr uint16_t Numpad5       = 0x65;
    inline constexpr uint16_t Numpad6       = 0x66;
    inline constexpr uint16_t Numpad7       = 0x67;
    inline constexpr uint16_t Numpad8       = 0x68;
    inline constexpr uint16_t Numpad9       = 0x69;
    inline constexpr uint16_t NumpadMultiply = 0x6A;
    inline constexpr uint16_t NumpadAdd      = 0x6B;
    inline constexpr uint16_t NumpadSubtract = 0x6D;
    inline constexpr uint16_t NumpadDecimal  = 0x6E;
    inline constexpr uint16_t NumpadDivide   = 0x6F;
    inline constexpr uint16_t F1             = 0x70;
    inline constexpr uint16_t F2             = 0x71;
    inline constexpr uint16_t F3             = 0x72;
    inline constexpr uint16_t F4             = 0x73;
    inline constexpr uint16_t F5             = 0x74;
    inline constexpr uint16_t F6             = 0x75;
    inline constexpr uint16_t F7             = 0x76;
    inline constexpr uint16_t F8             = 0x77;
    inline constexpr uint16_t F9             = 0x78;
    inline constexpr uint16_t F10            = 0x79;
    inline constexpr uint16_t F11            = 0x7A;
    inline constexpr uint16_t F12            = 0x7B;
    inline constexpr uint16_t Semicolon      = 0xBA;
    inline constexpr uint16_t Equals         = 0xBB;
    inline constexpr uint16_t Comma          = 0xBC;
    inline constexpr uint16_t Minus          = 0xBD;
    inline constexpr uint16_t Period         = 0xBE;
    inline constexpr uint16_t Slash          = 0xBF;
    inline constexpr uint16_t Backquote      = 0xC0;
    inline constexpr uint16_t LeftBracket    = 0xDB;
    inline constexpr uint16_t Backslash      = 0xDC;
    inline constexpr uint16_t RightBracket   = 0xDD;
    inline constexpr uint16_t Quote          = 0xDE;
}

} // namespace SE
