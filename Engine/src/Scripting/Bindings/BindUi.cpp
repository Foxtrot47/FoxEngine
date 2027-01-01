#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <tuple>
#include <vector>
#include "Engine/UI/UiContext.h"
#include "Engine/Scripting/ScriptApi.h"
#include "Engine/Scripting/ScriptContext.h"
#include "Engine/Scripting/ScriptTypes.h"

namespace SE::Scripting {

namespace {

// Ring buffer behind fox.Series.
struct ScriptSeries
{
    std::vector<float> data;
    size_t count = 0;
    uint64_t pushed = 0; // ever; the newest sample is pushed - 1

    float At(size_t oldestFirst) const
    {
        return data[(pushed - count + oldestFirst) % data.size()];
    }
};

// fox.Canvas: the recording of one canvas node, valid during its draw callback.
struct ScriptCanvas
{
    UiNodeId node = 0;
};

UiContext& RequireUi(ScriptContext& ctx)
{
    if (!ctx.ui)
        Raise("fox.ui is not available in this context");
    return *ctx.ui;
}

UiRawValue ToRawValue(const sol::object& value, const char* what)
{
    switch (value.get_type())
    {
    case sol::type::number: return UiRawValue::Number(value.as<double>());
    case sol::type::boolean: return UiRawValue::Bool(value.as<bool>());
    case sol::type::string: return UiRawValue::String(value.as<std::string>());
    case sol::type::userdata:
        if (value.is<ScriptVec3>())
        {
            const ScriptVec3 v = value.as<ScriptVec3>();
            UiRawValue raw;
            raw.type = UiRawValue::Type::List;
            raw.count = 3;
            raw.list[0] = static_cast<float>(v.x);
            raw.list[1] = static_cast<float>(v.y);
            raw.list[2] = static_cast<float>(v.z);
            return raw;
        }
        break;
    case sol::type::table:
    {
        const sol::table table = value.as<sol::table>();
        const size_t length = table.size();
        if (length < 1 || length > 4)
            break;
        UiRawValue raw;
        raw.type = UiRawValue::Type::List;
        raw.count = static_cast<int>(length);
        for (size_t i = 0; i < length; ++i)
        {
            const sol::object item = table.raw_get<sol::object>(i + 1);
            if (item.get_type() != sol::type::number)
                Raise("fox.ui: %s: a list value holds numbers only", what);
            raw.list[i] = item.as<float>();
        }
        return raw;
    }
    default:
        break;
    }
    Raise("fox.ui: %s cannot be a %s", what, lua_typename(value.lua_state(), static_cast<int>(value.get_type())));
}

UiColor ToColor(ScriptContext& ctx, const sol::object& value, UiColor fallback = UiRgba(255, 255, 255))
{
    if (!value.valid() || value.get_type() == sol::type::lua_nil)
        return fallback;
    UiColor color = 0;
    if (!UiParseColor(ToRawValue(value, "color"), RequireUi(ctx).Tokens(), color))
        Raise("fox.ui: '%s' is not a colour (\"#rrggbb\", \"#rrggbbaa\", \"$token\", fox.ui.rgba or fox.Vec3)",
              value.get_type() == sol::type::string ? value.as<std::string>().c_str() : "value");
    return color;
}

UiState ToState(const std::string& name)
{
    UiState state;
    if (!UiParseState(name, state))
        Raise("fox.ui: unknown state '%s' (base, hover, focus, checked, pressed, disabled)", name.c_str());
    return state;
}

int FontIndex(ScriptContext& ctx, const std::string& name)
{
    const int font = RequireUi(ctx).Fonts().Find(name);
    if (font < 0)
        Raise("fox.ui: unknown font '%s' (register it with fox.ui.font)", name.c_str());
    return font;
}

float F(double value) { return static_cast<float>(value); }

UiCanvasCommand& Record(ScriptContext& ctx, const ScriptCanvas& canvas, UiCanvasCommand::Type type)
{
    const UiContext::Canvas target = RequireUi(ctx).GetCanvas(canvas.node);
    if (!target.commands)
        Raise("fox.Canvas: the canvas was removed");
    UiCanvasCommand& command = target.commands->emplace_back();
    command.type = type;
    return command;
}

void SetValues(UiCanvasCommand& command, double a, double b, double c, double d, double e = 0.0, double f = 0.0)
{
    const double values[6] = { a, b, c, d, e, f };
    for (int i = 0; i < 6; ++i)
        command.v[i] = std::isfinite(values[i]) ? F(values[i]) : 0.0f;
}

void BindCanvas(ScriptApi& api, ScriptContext& ctx)
{
    using Type = UiCanvasCommand::Type;
    using Opt = sol::optional<double>;

    ApiDocs::Block& options = api.DocClass("fox.CanvasTextOptions", "Options of fox.Canvas:text.");
    options.fields = {
        { "font", "string?", "Font name (default \"default\")." },
        { "size", "number?", "Default 20." },
        { "align", "\"left\"|\"center\"|\"right\"?", "Which side of the text sits on x (default left)." },
        { "valign", "\"top\"|\"center\"|\"bottom\"?", "Which side sits on y (default top)." },
        { "tabular", "boolean?", "Digits share one width." },
    };

    api.Class<ScriptSeries>("Series",
        "A fixed-size history of numbers (telemetry traces): the oldest sample drops out\n"
        "when it is full. Create it with fox.ui.series, draw it with fox.Canvas:series.",
        sol::no_constructor)
        .ReadOnly("count", "integer", "Samples held.",
            [](const ScriptSeries& s) { return static_cast<lua_Integer>(s.count); })
        .ReadOnly("capacity", "integer", "Samples it can hold.",
            [](const ScriptSeries& s) { return static_cast<lua_Integer>(s.data.size()); })
        .ReadOnly("last", "number?", "The newest sample; nil when empty.",
            [](const ScriptSeries& s) { return s.count ? Opt(s.At(s.count - 1)) : Opt(); })
        .Method("push", "(value: number) -> nil", "Adds the newest sample.",
            [](ScriptSeries& s, double value) {
                s.data[s.pushed++ % s.data.size()] = std::isfinite(value) ? F(value) : 0.0f;
                s.count = (std::min)(s.count + 1, s.data.size());
            })
        .Method("get", "(index: integer) -> number?", "Sample by age: 1 is the oldest held.",
            [](const ScriptSeries& s, lua_Integer index) {
                return index >= 1 && index <= static_cast<lua_Integer>(s.count)
                    ? Opt(s.At(static_cast<size_t>(index - 1))) : Opt();
            })
        .Method("range", "() -> number, number", "Smallest and largest sample (0, 0 when empty).",
            [](const ScriptSeries& s) {
                float lo = s.count ? s.At(0) : 0.0f, hi = lo;
                for (size_t i = 1; i < s.count; ++i)
                {
                    lo = (std::min)(lo, s.At(i));
                    hi = (std::max)(hi, s.At(i));
                }
                return std::make_tuple(static_cast<double>(lo), static_cast<double>(hi));
            })
        .Method("clear", "() -> nil", "Drops every sample.", [](ScriptSeries& s) { s.count = 0; });

    api.Class<ScriptCanvas>("Canvas",
        "Drawing surface of a fox.ui.canvas element, passed to its draw callback and valid\n"
        "only inside it. Coordinates are points from the element's top-left corner;\n"
        "drawing is clipped to the element. Angles are degrees clockwise from 12 o'clock.\n"
        "Colours are anything a style colour accepts.",
        sol::no_constructor)
        .Method("rect", "(x: number, y: number, width: number, height: number, color: fox.UiColor, radius?: number) -> nil",
            "A filled rectangle.",
            [&ctx](const ScriptCanvas& c, double x, double y, double w, double h, const sol::object& color, Opt radius) {
                const UiColor fill = ToColor(ctx, color);
                UiCanvasCommand& command = Record(ctx, c, Type::Rect);
                command.color = fill;
                SetValues(command, x, y, w, h, radius.value_or(0.0));
            })
        .Method("border", "(x: number, y: number, width: number, height: number, color: fox.UiColor, thickness?: number, radius?: number) -> nil",
            "A rectangle outline, drawn inside the edges.",
            [&ctx](const ScriptCanvas& c, double x, double y, double w, double h, const sol::object& color,
                   Opt thickness, Opt radius) {
                const UiColor line = ToColor(ctx, color);
                UiCanvasCommand& command = Record(ctx, c, Type::Border);
                command.color = line;
                SetValues(command, x, y, w, h, radius.value_or(0.0), thickness.value_or(1.0));
            })
        .Method("gradient", "(x: number, y: number, width: number, height: number, from: fox.UiColor, to: fox.UiColor, angle?: number, radius?: number) -> nil",
            "A rectangle filled with a linear gradient (angle 0 left to right, 90 top to bottom; default 90).",
            [&ctx](const ScriptCanvas& c, double x, double y, double w, double h, const sol::object& from,
                   const sol::object& to, Opt angle, Opt radius) {
                const UiColor first = ToColor(ctx, from), second = ToColor(ctx, to);
                UiCanvasCommand& command = Record(ctx, c, Type::Gradient);
                command.color = first;
                command.color2 = second;
                SetValues(command, x, y, w, h, radius.value_or(0.0), angle.value_or(90.0));
            })
        .Method("line", "(x1: number, y1: number, x2: number, y2: number, color: fox.UiColor, thickness?: number) -> nil",
            "A line with round ends.",
            [&ctx](const ScriptCanvas& c, double x1, double y1, double x2, double y2, const sol::object& color,
                   Opt thickness) {
                const UiColor line = ToColor(ctx, color);
                UiCanvasCommand& command = Record(ctx, c, Type::Line);
                command.color = line;
                SetValues(command, x1, y1, x2, y2, thickness.value_or(1.0));
            })
        .Method("polyline", "(points: number[], color: fox.UiColor, thickness?: number, closed?: boolean) -> nil",
            "Connected lines through { x1, y1, x2, y2, ... }.",
            [&ctx](const ScriptCanvas& c, const sol::table& points, const sol::object& color, Opt thickness,
                   sol::optional<bool> closed) {
                const UiColor line = ToColor(ctx, color);
                UiCanvasCommand& command = Record(ctx, c, Type::Polyline);
                std::vector<float>& out = *ctx.ui->GetCanvas(c.node).points;
                command.color = line;
                command.v[0] = F(thickness.value_or(1.0));
                command.first = static_cast<uint32_t>(out.size());
                lua_State* L = points.lua_state();
                points.push(L);
                const lua_Integer length = static_cast<lua_Integer>(lua_rawlen(L, -1)) / 2 * 2;
                for (lua_Integer i = 1; i <= length; ++i)
                {
                    lua_rawgeti(L, -1, i);
                    out.push_back(F(lua_tonumber(L, -1)));
                    lua_pop(L, 1);
                }
                lua_pop(L, 1);
                if (closed.value_or(false) && length >= 4)
                {
                    const float x = out[command.first], y = out[command.first + 1];
                    out.push_back(x);
                    out.push_back(y);
                }
                command.count = static_cast<uint32_t>(out.size()) - command.first;
            })
        .Method("circle", "(x: number, y: number, radius: number, color: fox.UiColor) -> nil", "A filled circle.",
            [&ctx](const ScriptCanvas& c, double x, double y, double radius, const sol::object& color) {
                const UiColor fill = ToColor(ctx, color);
                UiCanvasCommand& command = Record(ctx, c, Type::Arc);
                command.color = fill;
                SetValues(command, x, y, radius, radius, 0.0, 360.0);
            })
        .Method("arc", "(x: number, y: number, radius: number, thickness: number, from: number, to: number, color: fox.UiColor) -> nil",
            "A ring segment inside radius (gauges); 0 to 360 is a full ring, thickness = radius a pie.",
            [&ctx](const ScriptCanvas& c, double x, double y, double radius, double thickness, double from, double to,
                   const sol::object& color) {
                const UiColor fill = ToColor(ctx, color);
                UiCanvasCommand& command = Record(ctx, c, Type::Arc);
                command.color = fill;
                SetValues(command, x, y, radius, thickness, from, to);
            })
        .Method("triangle", "(x1: number, y1: number, x2: number, y2: number, x3: number, y3: number, color: fox.UiColor) -> nil",
            "A filled triangle.",
            [&ctx](const ScriptCanvas& c, double x1, double y1, double x2, double y2, double x3, double y3,
                   const sol::object& color) {
                const UiColor fill = ToColor(ctx, color);
                UiCanvasCommand& command = Record(ctx, c, Type::Triangle);
                command.color = fill;
                SetValues(command, x1, y1, x2, y2, x3, y3);
            })
        .Method("text", "(x: number, y: number, text: string, color?: fox.UiColor, options?: fox.CanvasTextOptions) -> nil",
            "One line of text.",
            [&ctx](const ScriptCanvas& c, double x, double y, const std::string& text, const sol::object& color,
                   sol::optional<sol::table> options) {
                const UiColor fill = ToColor(ctx, color);
                double size = 20.0, alignX = 0.0, alignY = 0.0;
                int font = 0;
                bool tabular = false;
                if (options)
                {
                    size = options->get_or("size", 20.0);
                    tabular = options->get_or("tabular", false);
                    if (const sol::optional<std::string> name = (*options)["font"])
                        font = FontIndex(ctx, *name);
                    const std::string align = options->get_or<std::string>("align", "left");
                    const std::string valign = options->get_or<std::string>("valign", "top");
                    alignX = align == "center" ? 0.5 : align == "right" ? 1.0 : 0.0;
                    alignY = valign == "center" ? 0.5 : valign == "bottom" ? 1.0 : 0.0;
                }
                UiCanvasCommand& command = Record(ctx, c, Type::Text);
                command.color = fill;
                command.text = text;
                command.font = font;
                command.tabular = tabular;
                SetValues(command, x, y, size, alignX, alignY);
            })
        .Method("image", "(path: string, x: number, y: number, width: number, height: number, tint?: fox.UiColor, radius?: number) -> nil",
            "An image stretched over the rectangle.",
            [&ctx](const ScriptCanvas& c, const std::string& path, double x, double y, double w, double h,
                   const sol::object& tint, Opt radius) {
                const UiColor color = ToColor(ctx, tint);
                UiCanvasCommand& command = Record(ctx, c, Type::Image);
                command.color = color;
                command.text = path;
                SetValues(command, x, y, w, h, radius.value_or(0.0));
            })
        .Method("series", "(series: fox.Series, x: number, y: number, width: number, height: number, min: number, max: number, color: fox.UiColor, thickness?: number) -> nil",
            "A line graph of a history, newest at the right edge. width spans the full\n"
            "capacity; min maps to the bottom and max to the top (samples are clamped).",
            [&ctx](const ScriptCanvas& c, const ScriptSeries& series, double x, double y, double w, double h,
                   double min, double max, const sol::object& color, Opt thickness) {
                const UiColor line = ToColor(ctx, color);
                if (series.count < 2 || !(max > min) || !(w > 0.0))
                    return;
                for (const double value : { x, y, w, h, min, max })
                    if (!std::isfinite(value))
                        return;
                UiCanvasCommand& command = Record(ctx, c, Type::Polyline);
                std::vector<float>& out = *ctx.ui->GetCanvas(c.node).points;
                command.color = line;
                command.v[0] = F(thickness.value_or(1.5));
                command.first = static_cast<uint32_t>(out.size());
                const double step = w / static_cast<double>(series.data.size() - 1);
                // At most one point per 1.5 points of width, always the same samples
                // so the graph scrolls without shimmering.
                const uint64_t stride = static_cast<uint64_t>(
                    std::clamp(1.5 / step, 1.0, static_cast<double>(series.count)));
                const uint64_t first = series.pushed - series.count;
                const auto add = [&](uint64_t sample) {
                    const double value = series.data[sample % series.data.size()];
                    const double t = std::clamp((value - min) / (max - min), 0.0, 1.0);
                    out.push_back(F(x + w - static_cast<double>(series.pushed - 1 - sample) * step));
                    out.push_back(F(y + h * (1.0 - t)));
                };
                for (uint64_t i = (first + stride - 1) / stride * stride; i < series.pushed - 1; i += stride)
                    add(i);
                add(series.pushed - 1);
                command.count = static_cast<uint32_t>(out.size()) - command.first;
            });
}

} // namespace

void BindUi(ScriptApi& api, ScriptContext& ctx)
{
    BindCanvas(api, ctx);

    api.DocAlias("fox.UiColor",
        "A colour: \"#rgb\", \"#rrggbb\", \"#rrggbbaa\", \"$token\" from fox.ui.theme, \"white\",\n"
        "\"black\", \"transparent\", an integer from fox.ui.rgba or a fox.Vec3 (rgb 0..1). A\n"
        "\"/0.5\" suffix on a string scales its alpha.", { "string", "integer", "fox.Vec3" });
    api.DocAlias("fox.UiLength", "Points, a percentage of the parent (\"50%\") or \"auto\".", { "number", "string" });
    api.DocAlias("fox.UiSides", "One number for all sides, { vertical, horizontal } or { top, right, bottom, left }.",
                 { "number", "number[]" });
    api.DocAlias("fox.UiAnchor", "Reference point inside the parent.",
        { "\"top_left\"", "\"top\"", "\"top_right\"", "\"left\"", "\"center\"", "\"right\"", "\"bottom_left\"",
          "\"bottom\"", "\"bottom_right\"" });

    ApiDocs::Block& style = api.DocClass("fox.UiStyle",
        "Style properties, usable on elements, in fox.ui.styles classes and in state tables.\n"
        "Any value may be a \"$token\" from fox.ui.theme. On an element a function is a\n"
        "binding: it is called every frame and its result applied when it changes.");
    style.fields = {
        { "direction", "\"column\"|\"row\"|\"stack\"?", "Children below, beside or on top of each other (default column)." },
        { "wrap", "boolean?", "Rows continue on the next line." },
        { "width", "fox.UiLength?", "Default \"auto\": the content, or the space the parent stretches it to." },
        { "height", "fox.UiLength?", "" },
        { "min_width", "fox.UiLength?", "" }, { "max_width", "fox.UiLength?", "" },
        { "min_height", "fox.UiLength?", "" }, { "max_height", "fox.UiLength?", "" },
        { "grow", "number?", "Share of the parent's free space along its direction." },
        { "shrink", "number?", "Share of an overflow taken (default 1 with grow, else 0)." },
        { "padding", "fox.UiSides?", "" }, { "margin", "fox.UiSides?", "" },
        { "gap", "number?", "Space between children." },
        { "align", "\"stretch\"|\"start\"|\"center\"|\"end\"?", "Children across the direction (default stretch)." },
        { "align_self", "\"stretch\"|\"start\"|\"center\"|\"end\"?", "Overrides the parent's align." },
        { "justify", "\"start\"|\"center\"|\"end\"|\"between\"|\"around\"?", "Children along the direction." },
        { "absolute", "boolean?", "Out of the flow: placed by anchor, x and y in the parent." },
        { "anchor", "fox.UiAnchor?", "For roots, absolute elements and children of a stack (default top_left)." },
        { "x", "fox.UiLength?", "Offset from the anchor, right positive." },
        { "y", "fox.UiLength?", "Offset from the anchor, down positive." },
        { "overflow", "\"visible\"|\"hidden\"|\"scroll\"?", "hidden clips children; scroll also scrolls them vertically." },
        { "text_wrap", "boolean?", "Break lines at the element's width." },
        { "ellipsis", "boolean?", "Shorten text that does not fit with an ellipsis." },
        { "font", "string?", "Inherited. default (medium), regular, semibold, bold, black, italic, condensed,\ncondensed_semibold, condensed_bold, icons, or a fox.ui.font name." },
        { "font_size", "number?", "Inherited; default 20." },
        { "line_height", "number?", "Inherited; multiple of the font's line." },
        { "letter_spacing", "number?", "Inherited; points." },
        { "tabular", "boolean?", "Inherited; digits share one width, so changing numbers do not jitter." },
        { "text_align", "\"left\"|\"center\"|\"right\"?", "Inherited." },
        { "color", "fox.UiColor?", "Inherited text colour." },
        { "text_shadow", "fox.UiColor?", "Inherited; a drop shadow that keeps HUD text legible." },
        { "transition", "number?", "Inherited; seconds colours, opacity, translate and scale take to change." },
        { "background", "fox.UiColor?", "On elements and in classes also { from, to, angle = degrees } for a gradient." },
        { "background_end", "fox.UiColor?", "Gradient end." },
        { "gradient_angle", "number?", "0 left to right, 90 top to bottom (default)." },
        { "border", "{ [1]: number, [2]: fox.UiColor }?", "Shorthand for border_width and border_color." },
        { "border_color", "fox.UiColor?", "" }, { "border_width", "number?", "" },
        { "radius", "fox.UiSides?", "Corner radius, or { top_left, top_right, bottom_right, bottom_left }." },
        { "shadow", "{ [1]: fox.UiColor, [2]: number, [3]: number?, [4]: number? }?", "Shorthand: colour, blur, x and y offset." },
        { "shadow_color", "fox.UiColor?", "" }, { "shadow_blur", "number?", "" },
        { "shadow_x", "number?", "" }, { "shadow_y", "number?", "" },
        { "opacity", "number?", "0..1, for the element and its children." },
        { "translate_x", "number?", "Moves the drawing without affecting layout." },
        { "translate_y", "number?", "" },
        { "scale", "number?", "Scales the drawing around its centre." },
        { "skew", "number?", "Slants the box: horizontal shift per unit of height (0.2 leans right)." },
        { "image", "string?", "Image path drawn over the background." },
        { "image_tint", "fox.UiColor?", "" },
        { "image_fit", "\"stretch\"|\"contain\"|\"cover\"?", "" },
    };

    ApiDocs::Block& element = api.DocClass("fox.UiProps",
        "What an element constructor takes: style properties, the keys below and its children\n"
        "as array items. visible, text, class, checked, disabled and style properties may be\n"
        "functions (bindings).", "fox.UiStyle");
    element.fields = {
        { "id", "string?", "Name for fox.UiElement:find and fox.ui.find." },
        { "ref", "fun(element: fox.UiElement)?", "Receives the element once it exists." },
        { "class", "string?", "fox.ui.styles names, space-separated; later ones win." },
        { "visible", "boolean|fun(): boolean?", "Hidden elements take no space and their bindings do not run." },
        { "checked", "boolean|fun(): boolean?", "The checked state; a table is that state's style." },
        { "disabled", "boolean|fun(): boolean?", "Ignores input; a table is that state's style." },
        { "hover", "fox.UiStyle?", "Style while the pointer is over it." },
        { "focus", "fox.UiStyle?", "Style while selected by keyboard or gamepad." },
        { "pressed", "fox.UiStyle?", "Style while pressed." },
        { "update_rate", "number?", "Runs the bindings below it at most this many times a second." },
        { "focusable", "boolean?", "Reachable by keyboard and gamepad (default: when it has on_click or on_adjust)." },
        { "layer", "integer?", "Roots: higher layers draw above and take input first (default 0)." },
        { "during_loading", "boolean?", "Roots of autoloads: stays up, updates and draws while a scene loads (a loading screen)." },
        { "modal", "boolean?", "Roots: while visible, takes all input and keyboard/gamepad navigation." },
        { "on_click", "fun(element: fox.UiElement)?", "Clicked, or activated with Enter, Space or gamepad A." },
        { "on_drag", "fun(element: fox.UiElement, x: number, y: number)?", "Pressed or dragged; the pointer in the element, 0..1 (beyond outside)." },
        { "on_release", "fun(element: fox.UiElement)?", "A drag ended." },
        { "on_enter", "fun(element: fox.UiElement)?", "The pointer entered." },
        { "on_leave", "fun(element: fox.UiElement)?", "" },
        { "on_focus", "fun(element: fox.UiElement)?", "" },
        { "on_blur", "fun(element: fox.UiElement)?", "" },
        { "on_adjust", "fun(element: fox.UiElement, direction: integer)?", "Left (-1) or right (1) while focused." },
        { "on_cancel", "fun(element: fox.UiElement)?", "Modal roots: Escape or gamepad B." },
        { "on_update", "fun(element: fox.UiElement, dt: number)?", "Every frame while visible (real seconds)." },
    };

    ApiDocs::Block& handle = api.DocClass("fox.UiElement", "A live element of a mounted tree.");
    handle.functions = {
        { "set", "(key: string, value: any) -> nil", "Changes a style property, text, class, visible, checked or disabled. nil unsets a style property.", true },
        { "remove", "() -> nil", "Removes the element and its children.", true },
        { "find", "(id: string) -> fox.UiElement?", "The first descendant with that id.", true },
        { "add", "(description: fox.UiDescription) -> fox.UiElement", "Builds a tree as the last child.", true },
        { "rect", "() -> number, number, number, number", "x, y, width and height in points, relative to the view.", true },
        { "focus", "() -> nil", "Gives it keyboard and gamepad focus.", true },
        { "click", "() -> nil", "Runs its on_click.", true },
        { "scroll_to", "(offset: number) -> nil", "Scrolls an overflow = \"scroll\" element, in points from the top.", true },
        { "invalidate", "() -> nil", "Redraws a canvas with redraw = \"manual\".", true },
        { "is_visible", "() -> boolean", "Visible, with all its parents.", true },
    };
    ApiDocs::Block& description = api.DocClass("fox.UiDescription",
        "What element constructors return: a description of a tree, not live yet. Return one from\n"
        "on_ui, nest it as a child or pass it to mount_ui.");
    (void)description;

    api.Module("ui",
        "The game UI. A script's on_ui returns a tree of elements; bindings (functions as\n"
        "values) keep it current, event callbacks react to it, and styles come from classes\n"
        "and theme tokens that any script can replace:\n"
        "```lua\n"
        "local ui = fox.ui\n"
        "function Hud:on_ui()\n"
        "    return ui.row { anchor = \"bottom\", y = -24, gap = 8, class = \"panel\",\n"
        "        ui.text { class = \"title\", text = function() return string.format(\"%d\", self.score) end },\n"
        "        ui.button { text = \"Reset\", on_click = function() self.score = 0 end },\n"
        "    }\n"
        "end\n"
        "```\n"
        "Lengths are points: 1080 of them span the view's height (times fox.ui.scale), so\n"
        "layouts keep their proportions at any resolution. Mouse, keyboard and gamepad all\n"
        "work: arrows/D-pad move the focus in a modal root, Enter/A activates, Escape/B\n"
        "cancels.")
        .Property("scale", "number", "User scale of the whole interface, 0.5..2 (default 1).",
            [&ctx] { return ctx.uiScale; },
            [&ctx](double value) {
                if (!(value >= 0.5 && value <= 2.0))
                    Raise("fox.ui.scale must be 0.5..2 (got %g)", value);
                ctx.uiScale = value;
            })
        .Function("rgba", "(r: number, g: number, b: number, a?: number) -> integer",
            "Packs a colour from 0..1 components (alpha defaults to 1).",
            [](double r, double g, double b, sol::optional<double> a) {
                const auto channel = [](double v) {
                    return static_cast<uint32_t>(std::clamp(v, 0.0, 1.0) * 255.0 + 0.5);
                };
                return static_cast<lua_Integer>(UiRgba(channel(r), channel(g), channel(b), channel(a.value_or(1.0))));
            })
        .Function("screen_size", "() -> number, number", "Width and height of the game view in points.",
            [&ctx] {
                const UiSize size = RequireUi(ctx).ViewSize();
                return std::make_tuple(static_cast<double>(size.w), static_cast<double>(size.h));
            })
        .Function("wants_mouse", "() -> boolean",
            "True while the pointer is over an interactive element, dragging one, or a modal\n"
            "root is open (skip mouse-look clicks).",
            [&ctx] { return ctx.ui && ctx.ui->WantsMouse(); })
        .Function("wants_keyboard", "() -> boolean", "True while a text field has the focus or a modal root is open.",
            [&ctx] { return ctx.ui && ctx.ui->WantsKeyboard(); })
        .Function("font", "(name: string, path: string) -> nil",
            "Registers a TrueType/OpenType font (\"Assets/Fonts/Race.ttf\") for the font property.\n"
            "An existing name is replaced, so a game can swap \"default\" everywhere.",
            [&ctx](const std::string& name, const std::string& path) {
                std::string error;
                if (!RequireUi(ctx).Fonts().Load(name, path, &error))
                    Raise("fox.ui.font: %s", error.c_str());
            })
        .Function("text_width", "(text: string, size?: number, font?: string) -> number", "Width of a line of text in points.",
            [&ctx](const std::string& text, sol::optional<double> size, sol::optional<std::string> font) {
                UiContext& ui = RequireUi(ctx);
                UiTextStyle textStyle;
                textStyle.font = font ? FontIndex(ctx, *font) : 0;
                textStyle.pixelSize = (std::max)(static_cast<int>(std::lround(size.value_or(20.0) * ui.Scale())), 1);
                return static_cast<double>(ui.Fonts().MeasureLine(textStyle, text) / ui.Scale());
            })
        .Function("series", "(capacity: integer) -> fox.Series", "A history of that many samples (2..100000).",
            [](lua_Integer capacity) {
                if (capacity < 2 || capacity > 100000)
                    Raise("fox.ui.series: capacity must be 2..100000 (got %lld)", static_cast<long long>(capacity));
                auto series = std::make_shared<ScriptSeries>();
                series->data.resize(static_cast<size_t>(capacity));
                return series;
            })
        // Implemented in Engine/Scripts/fox/ui.lua.
        .LuaFunction("theme", "(tokens: table<string, any>) -> nil",
            "Sets theme tokens (colours, numbers, font names) used as \"$name\"; every element follows.\n"
            "The built-in styles use: text, text_dim, accent, on_accent, panel, panel_strong, line, control,\n"
            "control_hover, danger, warning, success, backdrop, radius, font_body, font_heading, font_numbers.")
        .LuaFunction("styles", "(classes: table<string, fox.UiStyle>) -> nil",
            "Defines or replaces style classes. A class may hold hover, focus, checked, pressed and\n"
            "disabled tables, applied in that order.")
        .LuaFunction("box", "(props: fox.UiProps) -> fox.UiDescription", "A container (direction from the props, default column).")
        .LuaFunction("col", "(props: fox.UiProps) -> fox.UiDescription", "Children from top to bottom.")
        .LuaFunction("row", "(props: fox.UiProps) -> fox.UiDescription", "Children from left to right, centred vertically.")
        .LuaFunction("stack", "(props: fox.UiProps) -> fox.UiDescription", "Children on top of each other, each placed by its anchor.")
        .LuaFunction("screen", "(props: fox.UiProps) -> fox.UiDescription", "A stack covering the view: the usual root.")
        .LuaFunction("scroll", "(props: fox.UiProps) -> fox.UiDescription", "A column that scrolls when its content is taller.")
        .LuaFunction("text", "(props: string|fox.UiProps) -> fox.UiDescription", "Text: a string, { \"string\", ... } or { text = ... }.")
        .LuaFunction("icon", "(props: string|fox.UiProps) -> fox.UiDescription",
            "A Material icon by name ({ \"play\", font_size = 24 }); fox.ui.icons maps names to characters.")
        .LuaFunction("image", "(props: string|fox.UiProps) -> fox.UiDescription", "An image: a path or { \"path\", width = ..., ... }.")
        .LuaFunction("canvas", "(props: fox.UiProps) -> fox.UiDescription",
            "Custom drawing: draw = function(canvas, width, height, element). redraw is \"always\"\n"
            "(default), a number of times per second, or \"manual\" (on resize and invalidate()).")
        .LuaFunction("spacer", "(size?: number) -> fox.UiDescription", "Fixed space, or all the free space without a size.")
        .LuaFunction("divider", "(props?: fox.UiProps) -> fox.UiDescription", "A thin line (class \"divider\").")
        .LuaFunction("each", "(props: fox.UiProps) -> fox.UiDescription",
            "A container with one child per item: items (a list or function), render =\n"
            "function(row) returning the child, and key = function(item, index) identifying an item\n"
            "across frames (default: its index). Bindings read row.item and row.index, which\n"
            "follow the list; children move with their key.")
        .LuaFunction("dynamic", "(props: fox.UiProps) -> fox.UiDescription",
            "A container rebuilt whenever key() returns something else: render = function(key)\n"
            "returns its child, or nil for none.")
        .LuaFunction("button", "(props: fox.UiProps) -> fox.UiDescription",
            "text, icon and on_click; class \"button\" (add \"primary\", \"danger\", \"ghost\" or your own). Children replace the label.")
        .LuaFunction("toggle", "(props: fox.UiProps) -> fox.UiDescription",
            "A labelled switch: label, hint, on_change = function(value), and its value from\n"
            "bind = { table, key } or value (a boolean or function).")
        .LuaFunction("slider", "(props: fox.UiProps) -> fox.UiDescription",
            "A labelled slider: label, hint, min, max, step, format (\"%.2f\" or function), on_change,\n"
            "and bind or value like toggle.")
        .LuaFunction("select", "(props: fox.UiProps) -> fox.UiDescription",
            "A labelled choice stepped with its arrows: label, hint, options (strings or { value =, label = }),\n"
            "on_change, and bind or value.")
        .LuaFunction("tabs", "(props: fox.UiProps) -> fox.UiDescription",
            "A row of tab buttons: tabs = { { id =, label =, icon = }, ... }, on_change, and bind or value (the id).")
        .LuaFunction("progress", "(props: fox.UiProps) -> fox.UiDescription",
            "A bar filled to value (0..1, number or function); fill sets its colour.")
        .LuaFunction("input", "(props: fox.UiProps) -> fox.UiDescription",
            "A single-line text field: placeholder, on_change = function(text), on_submit, and bind or value.")
        .LuaFunction("mount", "(description: fox.UiDescription) -> fox.UiElement",
            "Shows a tree that belongs to no script (it stays until removed). Scripts use on_ui or\n"
            "self:mount_ui, whose trees follow the script.")
        .LuaFunction("find", "(id: string) -> fox.UiElement?", "The first element with that id in any mounted tree.")
        .LuaFunction("dump", "() -> string", "Every visible element with its id, class, text and rectangle (debugging, agents).");
    api.Module("ui.icons", "Material icon characters by name, for text and fox.Canvas:text (font = \"icons\").");
}

sol::table CreateUiHost(sol::state_view lua, ScriptContext& ctx)
{
    sol::table host = lua.create_table();
    host.set_function("create", [&ctx](const std::string& kind) {
        return RequireUi(ctx).Create(kind == "text" ? UiNodeKind::Text : kind == "input" ? UiNodeKind::Input
                                     : kind == "canvas" ? UiNodeKind::Canvas : UiNodeKind::Box);
    });
    host.set_function("add", [&ctx](UiNodeId parent, UiNodeId child, sol::optional<int> index) {
        RequireUi(ctx).AddChild(parent, child, index.value_or(-1));
    });
    host.set_function("add_root", [&ctx](UiNodeId node, int layer, bool modal) {
        RequireUi(ctx).AddRoot(node, layer, modal);
    });
    host.set_function("remove", [&ctx](UiNodeId node) { RequireUi(ctx).Remove(node); });
    host.set_function("move", [&ctx](UiNodeId node, int index) { RequireUi(ctx).MoveChild(node, index); });
    host.set_function("text", [&ctx](UiNodeId node, const std::string& text) { RequireUi(ctx).SetText(node, text); });
    host.set_function("get_text", [&ctx](UiNodeId node) { return RequireUi(ctx).GetText(node); });
    host.set_function("visible", [&ctx](UiNodeId node, bool visible) { RequireUi(ctx).SetVisible(node, visible); });
    host.set_function("is_visible", [&ctx](UiNodeId node) { return RequireUi(ctx).IsVisible(node); });
    host.set_function("classes", [&ctx](UiNodeId node, const std::string& names) {
        std::vector<std::string> classes;
        for (size_t at = names.find_first_not_of(' '); at != std::string::npos; at = names.find_first_not_of(' ', at))
        {
            const size_t end = (std::min)(names.find(' ', at), names.size());
            classes.push_back(names.substr(at, end - at));
            at = end;
        }
        RequireUi(ctx).SetClasses(node, std::move(classes));
    });
    host.set_function("set", [&ctx](UiNodeId node, const std::string& state, const std::string& property,
                                    const sol::object& value) {
        std::string error;
        if (!RequireUi(ctx).SetStyle(node, ToState(state), property, ToRawValue(value, property.c_str()), error))
            Raise("fox.ui: %s", error.c_str());
    });
    host.set_function("unset", [&ctx](UiNodeId node, const std::string& state, const std::string& property) {
        RequireUi(ctx).UnsetStyle(node, ToState(state), property);
    });
    host.set_function("state", [&ctx](UiNodeId node, const std::string& state, bool on) {
        RequireUi(ctx).SetState(node, ToState(state), on);
    });
    host.set_function("interaction", [&ctx](UiNodeId node, uint32_t flags) {
        RequireUi(ctx).SetInteraction(node, flags);
    });
    host.set_function("focus", [&ctx](UiNodeId node) { RequireUi(ctx).SetFocus(node); });
    host.set_function("scroll", [&ctx](UiNodeId node, double offset) { RequireUi(ctx).ScrollTo(node, F(offset)); });
    host.set_function("rect", [&ctx](UiNodeId node) {
        const UiRect rect = RequireUi(ctx).GetRect(node);
        return std::make_tuple(static_cast<double>(rect.x), static_cast<double>(rect.y), static_cast<double>(rect.w),
                               static_cast<double>(rect.h));
    });
    host.set_function("canvas", [&ctx](UiNodeId node) {
        RequireUi(ctx).ClearCanvas(node);
        return ScriptCanvas{ node };
    });
    host.set_function("token", [&ctx](const std::string& name, const sol::object& value) {
        RequireUi(ctx).SetToken(name, ToRawValue(value, name.c_str()));
    });
    // rules: { state = { property = value } }
    host.set_function("define", [&ctx](const std::string& name, const sol::table& rules) {
        UiRuleSet set;
        for (const auto& [stateKey, properties] : rules)
        {
            const UiState state = ToState(stateKey.as<std::string>());
            for (const auto& [property, value] : properties.as<sol::table>())
            {
                const std::string key = property.as<std::string>();
                std::string error;
                if (!set.Set(state, key, ToRawValue(value, key.c_str()), error))
                    Raise("fox.ui.styles: '%s': %s", name.c_str(), error.c_str());
            }
        }
        RequireUi(ctx).DefineClass(name, std::move(set));
    });
    return host;
}

} // namespace SE::Scripting
