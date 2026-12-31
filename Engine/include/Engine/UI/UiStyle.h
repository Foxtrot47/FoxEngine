#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include "Engine/UI/UiTypes.h"

namespace SE {

class UiFontLibrary;

enum class UiDirection : uint8_t { Column, Row, Stack };
enum class UiAlign : uint8_t { Stretch, Start, Center, End };
enum class UiJustify : uint8_t { Start, Center, End, Between, Around };
enum class UiOverflow : uint8_t { Visible, Hidden, Scroll };
enum class UiAnchor : uint8_t
{
    TopLeft, Top, TopRight, Left, Center, Right, BottomLeft, Bottom, BottomRight
};
enum class UiImageFit : uint8_t { Stretch, Contain, Cover };

struct UiLength
{
    enum class Unit : uint8_t { Auto, Points, Percent };
    float value = 0.0f;
    Unit  unit = Unit::Auto;

    bool IsAuto() const { return unit == Unit::Auto; }
    bool operator==(const UiLength& o) const { return value == o.value && unit == o.unit; }
};

// Properties children take from their parent unless they set them.
struct UiInheritedStyle
{
    int      font = 0;
    float    fontSize = 20.0f;
    float    lineHeight = 0.0f;    // multiple of the font's own line; 0: 1
    float    letterSpacing = 0.0f;
    bool     tabular = false;
    UiAlign  textAlign = UiAlign::Start;
    UiColor  color = UiRgba(255, 255, 255);
    UiColor  textShadow = 0;
    float    transition = 0.0f;    // seconds a paint change takes

    bool operator==(const UiInheritedStyle& o) const;
    bool SameLayout(const UiInheritedStyle& o) const;
};

struct UiLayoutStyle
{
    UiDirection direction = UiDirection::Column;
    bool        wrap = false;      // rows: continue on the next line
    UiLength    width, height, minWidth, maxWidth, minHeight, maxHeight;
    float       grow = 0.0f;       // share of the free space along the parent
    float       shrink = -1.0f;    // share of an overflow taken; -1: 1 for growing children, else 0
    float       padding[4] = {};   // top, right, bottom, left
    float       margin[4] = {};
    float       gap = 0.0f;
    UiAlign     align = UiAlign::Stretch;  // children across the direction
    int8_t      alignSelf = -1;            // UiAlign, -1: the parent's align
    UiJustify   justify = UiJustify::Start;
    bool        absolute = false;  // out of the flow, placed by anchor in the parent's box
    UiAnchor    anchor = UiAnchor::TopLeft;
    UiLength    x, y;              // offset from the anchor
    UiOverflow  overflow = UiOverflow::Visible;
    bool        textWrap = false;
    bool        ellipsis = false;

    bool operator==(const UiLayoutStyle& o) const;
};

// Everything a transition interpolates.
struct UiPaintStyle
{
    UiColor background = 0;
    UiColor backgroundEnd = 0;     // gradient end
    UiColor borderColor = 0;
    UiColor shadowColor = 0;
    UiColor color = UiRgba(255, 255, 255);
    UiColor imageTint = UiRgba(255, 255, 255);
    float   opacity = 1.0f;
    float   translateX = 0.0f, translateY = 0.0f;
    float   scale = 1.0f;

    bool operator==(const UiPaintStyle& o) const;
    static UiPaintStyle Lerp(const UiPaintStyle& a, const UiPaintStyle& b, float t);
};

struct UiDecorStyle
{
    bool        gradient = false;
    float       gradientAngle = 90.0f; // degrees: 0 left to right, 90 top to bottom
    float       borderWidth = 0.0f;
    float       radius[4] = {};        // top-left, top-right, bottom-right, bottom-left
    float       shadowBlur = 0.0f, shadowX = 0.0f, shadowY = 0.0f;
    float       skew = 0.0f;
    std::string image;
    UiImageFit  imageFit = UiImageFit::Stretch;

    bool operator==(const UiDecorStyle& o) const;
};

struct UiComputedStyle
{
    UiInheritedStyle text;
    UiLayoutStyle    layout;
    UiPaintStyle     paint;
    UiDecorStyle     decor;
};

enum class UiState : uint8_t { Base, Hover, Focus, Checked, Pressed, Disabled, Count };
bool UiParseState(std::string_view name, UiState& out);

// A style value as authored in Lua: a number, boolean, string or up to four numbers.
struct UiRawValue
{
    enum class Type : uint8_t { Number, Bool, String, List };
    Type        type = Type::Number;
    double      number = 0.0;
    bool        boolean = false;
    std::string string;
    float       list[4] = {};
    int         count = 0;

    static UiRawValue Number(double value) { UiRawValue v; v.number = value; return v; }
    static UiRawValue Bool(bool value) { UiRawValue v; v.type = Type::Bool; v.boolean = value; return v; }
    static UiRawValue String(std::string value)
    {
        UiRawValue v;
        v.type = Type::String;
        v.string = std::move(value);
        return v;
    }
    static UiRawValue Color(UiColor value) { return Number(static_cast<double>(value)); }
};

// Named theme values ("$accent") any property can refer to.
using UiTokens = std::unordered_map<std::string, UiRawValue>;

// "#rgb", "#rrggbb", "#rrggbbaa", "white", "black", "transparent", an rgba
// integer or a list of 3-4 components (0..1). "/0.5" after a name or hex
// colour scales its alpha.
bool UiParseColor(const UiRawValue& value, const UiTokens& tokens, UiColor& out);

using UiPropId = uint8_t;

struct UiRule
{
    UiPropId   prop = 0;
    UiRawValue value;
};

// Rules per state, one per property.
struct UiRuleSet
{
    std::array<std::vector<UiRule>, static_cast<size_t>(UiState::Count)> states;

    // False with the reason in error for an unknown property or a value the
    // property cannot take. Tokens are checked when the style is resolved.
    bool Set(UiState state, std::string_view property, const UiRawValue& value, std::string& error);
    void Unset(UiState state, std::string_view property);
};

struct UiStyleContext
{
    const UiTokens&      tokens;
    const UiFontLibrary* fonts; // null while validating a rule
};
// Applies the rules over style; a rule whose token or font is unknown is skipped.
void UiApplyRules(const std::vector<UiRule>& rules, const UiStyleContext& context, UiComputedStyle& style);

} // namespace SE
