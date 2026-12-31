#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>

namespace SE {

// Straight-alpha RGBA8, red in the low byte (the fox.ui.rgba integer).
using UiColor = uint32_t;

constexpr UiColor UiRgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a = 255)
{
    return r | (g << 8) | (b << 16) | (a << 24);
}

constexpr uint32_t UiAlpha(UiColor color) { return color >> 24; }

// Scales the alpha channel by 0..1.
inline UiColor UiFade(UiColor color, float opacity)
{
    if (opacity >= 1.0f)
        return color;
    const uint32_t alpha = static_cast<uint32_t>(static_cast<float>(color >> 24) * (std::max)(opacity, 0.0f) + 0.5f);
    return (color & 0x00FFFFFFu) | (alpha << 24);
}

struct UiSize
{
    float w = 0.0f;
    float h = 0.0f;
};

struct UiRect
{
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    bool Contains(float px, float py) const { return px >= x && py >= y && px < x + w && py < y + h; }
    bool Empty() const { return w <= 0.0f || h <= 0.0f; }
    UiRect Intersect(const UiRect& o) const
    {
        const float x0 = (std::max)(x, o.x), y0 = (std::max)(y, o.y);
        const float x1 = (std::min)(x + w, o.x + o.w), y1 = (std::min)(y + h, o.y + o.h);
        return { x0, y0, (std::max)(x1 - x0, 0.0f), (std::max)(y1 - y0, 0.0f) };
    }
};

// Decodes the codepoint at text[i] and advances i; malformed bytes decode as U+FFFD.
uint32_t UiDecodeUtf8(std::string_view text, size_t& i);

} // namespace SE
