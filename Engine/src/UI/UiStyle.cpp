#include "Engine/UI/UiStyle.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <functional>
#include <tuple>
#include "Engine/UI/UiFont.h"

namespace SE {

namespace {

template <size_t N>
bool SameArray(const float (&a)[N], const float (&b)[N]) { return std::equal(a, a + N, b); }

float Mix(float a, float b, float t) { return a + (b - a) * t; }

// Interpolates premultiplied, so fading from "transparent" keeps the target's hue.
UiColor MixColor(UiColor a, UiColor b, float t)
{
    if (a == b)
        return b;
    const float alphaA = static_cast<float>(a >> 24) * (1.0f - t), alphaB = static_cast<float>(b >> 24) * t;
    const float alpha = alphaA + alphaB;
    if (alpha <= 0.0f)
        return b & 0x00FFFFFFu;
    UiColor out = static_cast<uint32_t>(alpha + 0.5f) << 24;
    for (int shift = 0; shift < 24; shift += 8)
    {
        const float channel = (static_cast<float>((a >> shift) & 255) * alphaA +
                               static_cast<float>((b >> shift) & 255) * alphaB) / alpha;
        out |= static_cast<uint32_t>(channel + 0.5f) << shift;
    }
    return out;
}

} // namespace

bool UiInheritedStyle::SameLayout(const UiInheritedStyle& o) const
{
    return font == o.font && fontSize == o.fontSize && lineHeight == o.lineHeight &&
           letterSpacing == o.letterSpacing && tabular == o.tabular;
}

bool UiInheritedStyle::operator==(const UiInheritedStyle& o) const
{
    return SameLayout(o) && textAlign == o.textAlign && color == o.color && textShadow == o.textShadow &&
           transition == o.transition;
}

bool UiLayoutStyle::operator==(const UiLayoutStyle& o) const
{
    const auto fields = [](const UiLayoutStyle& s) {
        return std::tie(s.direction, s.wrap, s.width, s.height, s.minWidth, s.maxWidth, s.minHeight, s.maxHeight,
                        s.grow, s.shrink, s.gap, s.align, s.alignSelf, s.justify, s.absolute, s.anchor, s.x, s.y,
                        s.overflow, s.textWrap, s.ellipsis);
    };
    return fields(*this) == fields(o) && SameArray(padding, o.padding) && SameArray(margin, o.margin);
}

bool UiPaintStyle::operator==(const UiPaintStyle& o) const
{
    const auto fields = [](const UiPaintStyle& s) {
        return std::tie(s.background, s.backgroundEnd, s.borderColor, s.shadowColor, s.color, s.imageTint, s.opacity,
                        s.translateX, s.translateY, s.scale);
    };
    return fields(*this) == fields(o);
}

UiPaintStyle UiPaintStyle::Lerp(const UiPaintStyle& a, const UiPaintStyle& b, float t)
{
    UiPaintStyle out;
    out.background = MixColor(a.background, b.background, t);
    out.backgroundEnd = MixColor(a.backgroundEnd, b.backgroundEnd, t);
    out.borderColor = MixColor(a.borderColor, b.borderColor, t);
    out.shadowColor = MixColor(a.shadowColor, b.shadowColor, t);
    out.color = MixColor(a.color, b.color, t);
    out.imageTint = MixColor(a.imageTint, b.imageTint, t);
    out.opacity = Mix(a.opacity, b.opacity, t);
    out.translateX = Mix(a.translateX, b.translateX, t);
    out.translateY = Mix(a.translateY, b.translateY, t);
    out.scale = Mix(a.scale, b.scale, t);
    return out;
}

bool UiDecorStyle::operator==(const UiDecorStyle& o) const
{
    const auto fields = [](const UiDecorStyle& s) {
        return std::tie(s.gradient, s.gradientAngle, s.borderWidth, s.shadowBlur, s.shadowX, s.shadowY, s.skew,
                        s.image, s.imageFit);
    };
    return fields(*this) == fields(o) && SameArray(radius, o.radius);
}

bool UiParseState(std::string_view name, UiState& out)
{
    static constexpr std::string_view k_names[] = { "base", "hover", "focus", "checked", "pressed", "disabled" };
    for (size_t i = 0; i < std::size(k_names); ++i)
        if (k_names[i] == name)
        {
            out = static_cast<UiState>(i);
            return true;
        }
    return false;
}

// --- Values ---------------------------------------------------------------------------

namespace {

bool ParseHex(std::string_view text, UiColor& out)
{
    uint32_t value = 0;
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    if (ec != std::errc() || end != text.data() + text.size())
        return false;
    switch (text.size())
    {
    case 3:
        out = UiRgba(((value >> 8) & 15) * 17, ((value >> 4) & 15) * 17, (value & 15) * 17);
        return true;
    case 6:
        out = UiRgba((value >> 16) & 255, (value >> 8) & 255, value & 255);
        return true;
    case 8:
        out = UiRgba(value >> 24, (value >> 16) & 255, (value >> 8) & 255, value & 255);
        return true;
    default:
        return false;
    }
}

bool ParseFloat(std::string_view text, float& out)
{
    const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
    return ec == std::errc() && end == text.data() + text.size();
}

bool ParseLength(const UiRawValue& value, UiLength& out)
{
    if (value.type == UiRawValue::Type::Number)
    {
        out = { static_cast<float>(value.number), UiLength::Unit::Points };
        return true;
    }
    if (value.type != UiRawValue::Type::String)
        return false;
    if (value.string == "auto")
    {
        out = {};
        return true;
    }
    const std::string_view text = value.string;
    if (text.size() < 2 || text.back() != '%' || !ParseFloat(text.substr(0, text.size() - 1), out.value))
        return false;
    out.unit = UiLength::Unit::Percent;
    return true;
}

// One number for every side, two for (vertical, horizontal), or all four.
bool ParseSides(const UiRawValue& value, float (&out)[4])
{
    if (value.type == UiRawValue::Type::Number)
    {
        std::fill(out, out + 4, static_cast<float>(value.number));
        return true;
    }
    if (value.type != UiRawValue::Type::List || (value.count != 2 && value.count != 4))
        return false;
    for (int i = 0; i < 4; ++i)
        out[i] = value.list[value.count == 2 ? i % 2 : i];
    return true;
}

template <typename E>
struct EnumName
{
    std::string_view name;
    E value;
};

template <typename E, size_t N>
bool ParseEnum(const UiRawValue& value, const EnumName<E> (&names)[N], E& out)
{
    if (value.type != UiRawValue::Type::String)
        return false;
    for (const auto& entry : names)
        if (entry.name == value.string)
        {
            out = entry.value;
            return true;
        }
    return false;
}

constexpr EnumName<UiDirection> k_directions[] = {
    { "column", UiDirection::Column }, { "row", UiDirection::Row }, { "stack", UiDirection::Stack } };
constexpr EnumName<UiAlign> k_aligns[] = {
    { "stretch", UiAlign::Stretch }, { "start", UiAlign::Start }, { "center", UiAlign::Center },
    { "end", UiAlign::End } };
constexpr EnumName<UiAlign> k_textAligns[] = {
    { "left", UiAlign::Start }, { "center", UiAlign::Center }, { "right", UiAlign::End } };
constexpr EnumName<UiJustify> k_justifies[] = {
    { "start", UiJustify::Start }, { "center", UiJustify::Center }, { "end", UiJustify::End },
    { "between", UiJustify::Between }, { "around", UiJustify::Around } };
constexpr EnumName<UiOverflow> k_overflows[] = {
    { "visible", UiOverflow::Visible }, { "hidden", UiOverflow::Hidden }, { "scroll", UiOverflow::Scroll } };
constexpr EnumName<UiAnchor> k_anchors[] = {
    { "top_left", UiAnchor::TopLeft }, { "top", UiAnchor::Top }, { "top_right", UiAnchor::TopRight },
    { "left", UiAnchor::Left }, { "center", UiAnchor::Center }, { "right", UiAnchor::Right },
    { "bottom_left", UiAnchor::BottomLeft }, { "bottom", UiAnchor::Bottom },
    { "bottom_right", UiAnchor::BottomRight } };
constexpr EnumName<UiImageFit> k_fits[] = {
    { "stretch", UiImageFit::Stretch }, { "contain", UiImageFit::Contain }, { "cover", UiImageFit::Cover } };

using Apply = bool (*)(const UiRawValue&, const UiStyleContext&, UiComputedStyle&);

struct Property
{
    std::string name;
    const char* expects;
    Apply apply;
};

bool ParseNumber(const UiRawValue& value, float& out)
{
    if (value.type != UiRawValue::Type::Number || !std::isfinite(value.number))
        return false;
    out = static_cast<float>(value.number);
    return true;
}

bool ParseBool(const UiRawValue& value, bool& out)
{
    if (value.type != UiRawValue::Type::Bool)
        return false;
    out = value.boolean;
    return true;
}

#define FOX_UI_PROP(name, expects, ...) \
    { name, expects, [](const UiRawValue& v, const UiStyleContext& c, UiComputedStyle& s) -> bool { \
        (void)c; __VA_ARGS__ } }

constexpr const char* k_length = "a number, \"50%\" or \"auto\"";
constexpr const char* k_color = "a colour (\"#rrggbb\", \"#rrggbbaa\", \"$token\", fox.ui.rgba or fox.Vec3)";
constexpr const char* k_sides = "a number, { vertical, horizontal } or { top, right, bottom, left }";

const std::vector<Property>& Properties()
{
    static const std::vector<Property> properties = {
        FOX_UI_PROP("direction", "\"row\", \"column\" or \"stack\"", return ParseEnum(v, k_directions, s.layout.direction);),
        FOX_UI_PROP("wrap", "a boolean", return ParseBool(v, s.layout.wrap);),
        FOX_UI_PROP("width", k_length, return ParseLength(v, s.layout.width);),
        FOX_UI_PROP("height", k_length, return ParseLength(v, s.layout.height);),
        FOX_UI_PROP("min_width", k_length, return ParseLength(v, s.layout.minWidth);),
        FOX_UI_PROP("max_width", k_length, return ParseLength(v, s.layout.maxWidth);),
        FOX_UI_PROP("min_height", k_length, return ParseLength(v, s.layout.minHeight);),
        FOX_UI_PROP("max_height", k_length, return ParseLength(v, s.layout.maxHeight);),
        FOX_UI_PROP("grow", "a number", return ParseNumber(v, s.layout.grow);),
        FOX_UI_PROP("shrink", "a number", return ParseNumber(v, s.layout.shrink);),
        FOX_UI_PROP("padding", k_sides, return ParseSides(v, s.layout.padding);),
        FOX_UI_PROP("margin", k_sides, return ParseSides(v, s.layout.margin);),
        FOX_UI_PROP("gap", "a number", return ParseNumber(v, s.layout.gap);),
        FOX_UI_PROP("align", "\"stretch\", \"start\", \"center\" or \"end\"", return ParseEnum(v, k_aligns, s.layout.align);),
        FOX_UI_PROP("align_self", "\"stretch\", \"start\", \"center\" or \"end\"",
            UiAlign align;
            if (!ParseEnum(v, k_aligns, align)) return false;
            s.layout.alignSelf = static_cast<int8_t>(align);
            return true;),
        FOX_UI_PROP("justify", "\"start\", \"center\", \"end\", \"between\" or \"around\"",
            return ParseEnum(v, k_justifies, s.layout.justify);),
        FOX_UI_PROP("absolute", "a boolean", return ParseBool(v, s.layout.absolute);),
        FOX_UI_PROP("anchor", "\"top_left\", \"top\", \"top_right\", \"left\", \"center\", \"right\", \"bottom_left\", \"bottom\" or \"bottom_right\"",
            return ParseEnum(v, k_anchors, s.layout.anchor);),
        FOX_UI_PROP("x", k_length, return ParseLength(v, s.layout.x);),
        FOX_UI_PROP("y", k_length, return ParseLength(v, s.layout.y);),
        FOX_UI_PROP("overflow", "\"visible\", \"hidden\" or \"scroll\"", return ParseEnum(v, k_overflows, s.layout.overflow);),
        FOX_UI_PROP("text_wrap", "a boolean", return ParseBool(v, s.layout.textWrap);),
        FOX_UI_PROP("ellipsis", "a boolean", return ParseBool(v, s.layout.ellipsis);),
        FOX_UI_PROP("font", "a font name",
            const int font = v.type == UiRawValue::Type::String && c.fonts ? c.fonts->Find(v.string) : -1;
            if (font < 0) return false;
            s.text.font = font;
            return true;),
        FOX_UI_PROP("font_size", "a number", return ParseNumber(v, s.text.fontSize) && s.text.fontSize > 0.0f;),
        FOX_UI_PROP("line_height", "a number", return ParseNumber(v, s.text.lineHeight);),
        FOX_UI_PROP("letter_spacing", "a number", return ParseNumber(v, s.text.letterSpacing);),
        FOX_UI_PROP("tabular", "a boolean", return ParseBool(v, s.text.tabular);),
        FOX_UI_PROP("text_align", "\"left\", \"center\" or \"right\"", return ParseEnum(v, k_textAligns, s.text.textAlign);),
        FOX_UI_PROP("color", k_color, return UiParseColor(v, c.tokens, s.text.color);),
        FOX_UI_PROP("text_shadow", k_color, return UiParseColor(v, c.tokens, s.text.textShadow);),
        FOX_UI_PROP("transition", "seconds", return ParseNumber(v, s.text.transition);),
        FOX_UI_PROP("background", k_color,
            if (!UiParseColor(v, c.tokens, s.paint.background)) return false;
            s.decor.gradient = false;
            return true;),
        FOX_UI_PROP("background_end", k_color,
            if (!UiParseColor(v, c.tokens, s.paint.backgroundEnd)) return false;
            s.decor.gradient = true;
            return true;),
        FOX_UI_PROP("gradient_angle", "degrees", return ParseNumber(v, s.decor.gradientAngle);),
        FOX_UI_PROP("border_color", k_color, return UiParseColor(v, c.tokens, s.paint.borderColor);),
        FOX_UI_PROP("border_width", "a number", return ParseNumber(v, s.decor.borderWidth);),
        FOX_UI_PROP("radius", "a number or { top_left, top_right, bottom_right, bottom_left }", return ParseSides(v, s.decor.radius);),
        FOX_UI_PROP("shadow_color", k_color, return UiParseColor(v, c.tokens, s.paint.shadowColor);),
        FOX_UI_PROP("shadow_blur", "a number", return ParseNumber(v, s.decor.shadowBlur);),
        FOX_UI_PROP("shadow_x", "a number", return ParseNumber(v, s.decor.shadowX);),
        FOX_UI_PROP("shadow_y", "a number", return ParseNumber(v, s.decor.shadowY);),
        FOX_UI_PROP("opacity", "a number", return ParseNumber(v, s.paint.opacity);),
        FOX_UI_PROP("translate_x", "a number", return ParseNumber(v, s.paint.translateX);),
        FOX_UI_PROP("translate_y", "a number", return ParseNumber(v, s.paint.translateY);),
        FOX_UI_PROP("scale", "a number", return ParseNumber(v, s.paint.scale);),
        FOX_UI_PROP("skew", "a number", return ParseNumber(v, s.decor.skew);),
        FOX_UI_PROP("image", "an image path",
            if (v.type != UiRawValue::Type::String) return false;
            s.decor.image = v.string;
            return true;),
        FOX_UI_PROP("image_tint", k_color, return UiParseColor(v, c.tokens, s.paint.imageTint);),
        FOX_UI_PROP("image_fit", "\"stretch\", \"contain\" or \"cover\"", return ParseEnum(v, k_fits, s.decor.imageFit);),
    };
    return properties;
}

#undef FOX_UI_PROP

int FindProperty(std::string_view name)
{
    static const std::unordered_map<std::string_view, int> byName = [] {
        std::unordered_map<std::string_view, int> map;
        const auto& properties = Properties();
        for (size_t i = 0; i < properties.size(); ++i)
            map.emplace(properties[i].name, static_cast<int>(i));
        return map;
    }();
    const auto found = byName.find(name);
    return found == byName.end() ? -1 : found->second;
}

bool IsToken(const UiRawValue& value)
{
    return value.type == UiRawValue::Type::String && value.string.size() > 1 && value.string[0] == '$';
}

} // namespace

bool UiParseColor(const UiRawValue& value, const UiTokens& tokens, UiColor& out)
{
    switch (value.type)
    {
    case UiRawValue::Type::Number:
        if (value.number < 0.0 || value.number > 4294967295.0)
            return false;
        out = static_cast<UiColor>(value.number);
        return true;
    case UiRawValue::Type::List:
    {
        if (value.count < 3)
            return false;
        const auto channel = [&](int i) {
            return static_cast<uint32_t>(std::clamp(value.list[i], 0.0f, 1.0f) * 255.0f + 0.5f);
        };
        out = UiRgba(channel(0), channel(1), channel(2), value.count > 3 ? channel(3) : 255);
        return true;
    }
    case UiRawValue::Type::String:
        break;
    default:
        return false;
    }

    std::string_view text = value.string;
    float alpha = 1.0f;
    if (const size_t slash = text.find('/'); slash != std::string_view::npos)
    {
        if (!ParseFloat(text.substr(slash + 1), alpha))
            return false;
        text = text.substr(0, slash);
    }
    if (text.empty())
        return false;
    bool ok = true;
    if (text[0] == '#')
        ok = ParseHex(text.substr(1), out);
    else if (text[0] == '$')
    {
        const auto token = tokens.find(std::string(text.substr(1)));
        // One level: a token naming another token is resolved when it is defined.
        ok = token != tokens.end() && !IsToken(token->second) && UiParseColor(token->second, tokens, out);
    }
    else if (text == "white")
        out = UiRgba(255, 255, 255);
    else if (text == "black")
        out = UiRgba(0, 0, 0);
    else if (text == "transparent")
        out = 0;
    else
        ok = false;
    if (ok)
        out = UiFade(out, alpha);
    return ok;
}

bool UiRuleSet::Set(UiState state, std::string_view property, const UiRawValue& value, std::string& error)
{
    const int index = FindProperty(property);
    if (index < 0)
    {
        error = "unknown property '" + std::string(property) + "'";
        return false;
    }
    const Property& entry = Properties()[static_cast<size_t>(index)];
    const bool deferred = value.type == UiRawValue::Type::String && !value.string.empty() &&
                          (value.string[0] == '$' || property == "font");
    if (!deferred)
    {
        static const UiTokens k_noTokens;
        UiComputedStyle scratch;
        const UiStyleContext context{ k_noTokens, nullptr };
        if (!entry.apply(value, context, scratch))
        {
            error = entry.name + " expects " + entry.expects;
            return false;
        }
    }
    auto& rules = states[static_cast<size_t>(state)];
    const UiPropId prop = static_cast<UiPropId>(index);
    // In property order, so "background" (flat) always precedes "background_end".
    const auto at = std::find_if(rules.begin(), rules.end(), [&](const UiRule& r) { return r.prop >= prop; });
    if (at != rules.end() && at->prop == prop)
        at->value = value;
    else
        rules.insert(at, { prop, value });
    return true;
}

void UiRuleSet::Unset(UiState state, std::string_view property)
{
    const int index = FindProperty(property);
    auto& rules = states[static_cast<size_t>(state)];
    rules.erase(std::remove_if(rules.begin(), rules.end(), [&](const UiRule& r) { return r.prop == index; }),
                rules.end());
}

void UiApplyRules(const std::vector<UiRule>& rules, const UiStyleContext& context, UiComputedStyle& style)
{
    const auto& properties = Properties();
    for (const UiRule& rule : rules)
    {
        const UiRawValue* value = &rule.value;
        // Whole-value tokens work for any property; "$accent/0.5" is colour syntax.
        if (IsToken(*value) && value->string.find('/') == std::string::npos)
        {
            const auto token = context.tokens.find(value->string.substr(1));
            if (token == context.tokens.end())
                continue;
            value = &token->second;
        }
        properties[rule.prop].apply(*value, context, style);
    }
}

} // namespace SE
