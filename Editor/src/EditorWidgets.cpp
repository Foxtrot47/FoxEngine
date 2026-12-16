#include "EditorWidgets.h"
#include "EditorIcons.h"
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <type_traits>

namespace Editor::Widgets {

void Tooltip(const char* text)
{
    if (text && text[0] != '\0' &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("%s", text);
}

bool IconButton(const char* id, const char* icon, const char* tooltip, bool active, float size)
{
    const float side = size > 0.0f ? size : ImGui::GetFrameHeight();
    ImGui::PushID(id);
    const bool pressed  = ImGui::InvisibleButton("##icon", { side, side });
    const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    const bool hovered  = !disabled && ImGui::IsItemHovered();
    const bool held     = !disabled && ImGui::IsItemActive();
    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 mx = ImGui::GetItemRectMax();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImU32 bg = 0;
    if (active)
    {
        const ImU32 raw = held    ? IM_COL32(28, 104, 196, 255)
                        : hovered ? IM_COL32(52, 142, 245, 255)
                                  : k_accentColor;
        bg = ImGui::GetColorU32(raw);
    }
    else if (held)
        bg = ImGui::GetColorU32(ImGuiCol_ButtonActive);
    else if (hovered)
        bg = ImGui::GetColorU32(ImGuiCol_ButtonHovered);
    if (bg != 0)
        dl->AddRectFilled(mn, mx, bg, ImGui::GetStyle().FrameRounding);

    const ImVec2 glyph = ImGui::CalcTextSize(icon);
    const ImU32 fg = active ? ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, 1.0f))
                            : ImGui::GetColorU32(ImGuiCol_Text);
    dl->AddText({ mn.x + (side - glyph.x) * 0.5f, mn.y + (side - glyph.y) * 0.5f }, fg, icon);
    Tooltip(tooltip);
    ImGui::PopID();
    return pressed;
}

bool IconTextButton(const char* icon, const char* label, const char* tooltip)
{
    char text[160];
    snprintf(text, sizeof(text), "%s  %s", icon, label);
    const bool pressed = ImGui::Button(text);
    Tooltip(tooltip);
    return pressed;
}

void ToolbarSeparator()
{
    ImGui::SameLine(0.0f, 6.0f);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float h = ImGui::GetFrameHeight();
    ImGui::GetWindowDrawList()->AddLine({ pos.x, pos.y + 3.0f }, { pos.x, pos.y + h - 3.0f },
                                        ImGui::GetColorU32(ImGuiCol_Separator), 1.0f);
    ImGui::Dummy({ 1.0f, h });
    ImGui::SameLine(0.0f, 6.0f);
}

namespace {
constexpr ImU32 k_popupBorder    = IM_COL32(58, 58, 58, 255);
constexpr ImU32 k_popupSeparator = IM_COL32(255, 255, 255, 24);
constexpr ImU32 k_sectionText    = IM_COL32(150, 150, 150, 255);
constexpr ImVec2 k_popupPadding  = { 10.0f, 8.0f };
constexpr ImVec2 k_popupSpacing  = { 8.0f, 5.0f };
template <typename BeginFn>
bool BeginStyledPopup(BeginFn&& beginFn)
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, k_popupPadding);
    ImGui::PushStyleColor(ImGuiCol_Border, k_popupBorder);
    ImGui::PushStyleColor(ImGuiCol_Separator, k_popupSeparator);
    const bool open = beginFn();
    ImGui::PopStyleVar();
    if (!open)
    {
        ImGui::PopStyleColor(2);
        return false;
    }
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, k_popupSpacing);
    return true;
}
} // namespace

bool BeginMenu(const char* label, bool enabled, const char* icon)
{
    return BeginStyledPopup([&] {
        return icon ? ImGui::BeginMenuEx(label, icon, enabled)
                    : ImGui::BeginMenu(label, enabled);
    });
}

void EndMenu()
{
    ImGui::PopStyleVar();
    ImGui::EndMenu();
    ImGui::PopStyleColor(2);
}

bool BeginPopup(const char* id, ImGuiWindowFlags flags)
{
    return BeginStyledPopup([&] { return ImGui::BeginPopup(id, flags); });
}

bool BeginPopupContextItem(const char* id, ImGuiPopupFlags flags)
{
    return BeginStyledPopup([&] { return ImGui::BeginPopupContextItem(id, flags); });
}

void EndPopup()
{
    ImGui::PopStyleVar();
    ImGui::EndPopup();
    ImGui::PopStyleColor(2);
}

void MenuSection(const char* label)
{
    const bool atTop = ImGui::GetCursorPosY() <= ImGui::GetCursorStartPos().y + 2.0f;
    if (!atTop)
    {
        ImGui::Dummy({ 0.0f, 2.0f });
        ImGui::Separator();
        ImGui::Dummy({ 0.0f, 1.0f });
    }
    ImGui::PushStyleColor(ImGuiCol_Text, k_sectionText);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
}

void MenuSeparator()
{
    ImGui::Dummy({ 0.0f, 1.0f });
    ImGui::Separator();
    ImGui::Dummy({ 0.0f, 1.0f });
}

namespace {

struct SpinSliderState
{
    ImGuiID activeId        = 0;
    ImGuiID textModeId      = 0;
    bool    isDragging      = false;
    bool    justEnteredText = false;
    double  internalValue   = 0.0;
    double  preDragValue    = 0.0;
    double  textEntryValue  = 0.0;
    float   distanceDragged = 0.0f;
    char    editBuf[128]    = {};
};

SpinSliderState s_spin;

constexpr double k_logPower = 3.0;

double ValueToFraction(double value, double vMin, double vMax, bool isLog)
{
    if (vMax <= vMin)
        return 0.0;
    const double clamped = std::clamp(value, vMin, vMax);
    if (!isLog)
        return (clamped - vMin) / (vMax - vMin);
    if (vMin > 0.0)
        return std::clamp(std::log(clamped / vMin) / std::log(vMax / vMin), 0.0, 1.0);
    if (vMin == 0.0)
        return std::pow(clamped / vMax, 1.0 / k_logPower);
    if (vMax <= 0.0)
        return 1.0 - std::pow((vMax - clamped) / (vMax - vMin), 1.0 / k_logPower);
    return (clamped - vMin) / (vMax - vMin);
}

double FractionToValue(double fraction, double vMin, double vMax, bool isLog)
{
    if (vMax <= vMin)
        return vMin;
    const double t = std::clamp(fraction, 0.0, 1.0);
    if (!isLog)
        return vMin + t * (vMax - vMin);
    if (vMin > 0.0)
        return std::clamp(vMin * std::pow(vMax / vMin, t), vMin, vMax);
    if (vMin == 0.0)
        return vMax * std::pow(t, k_logPower);
    if (vMax <= 0.0)
        return vMax - (vMax - vMin) * std::pow(1.0 - t, k_logPower);
    return vMin + t * (vMax - vMin);
}

bool ParseNumericInput(const char* text, double& out)
{
    if (!text)
        return false;
    const char* p = text;
    while (*p == ' ' || *p == '\t')
        ++p;
    if (*p == '\0')
        return false;
    char* end = nullptr;
    const double parsed = std::strtod(p, &end);
    if (end == p || !std::isfinite(parsed))
        return false;
    out = parsed;
    return true;
}

template <typename T>
bool SpinBoxImpl(const char* id, T* v, T vMin, T vMax, float speed, bool isSlider,
                 const char* format, ImGuiSliderFlags flags, float width, ImU32 colorMarker)
{
    constexpr bool isInt = std::is_integral_v<T>;
    const bool hasBounds = vMin < vMax;
    const bool isLog = isSlider && hasBounds && !isInt && (flags & ImGuiSliderFlags_Logarithmic) != 0;
    const char* fmt = (format && format[0] != '\0') ? format : (isInt ? "%d" : "%.3f");

    const float w = width > 0.0f ? width : ImGui::CalcItemWidth();
    const float h = ImGui::GetFrameHeight();
    const ImGuiID widgetId = ImGui::GetID(id);
    bool changed = false;

    if (s_spin.textModeId == widgetId)
    {
        if (s_spin.justEnteredText)
        {
            s_spin.justEnteredText = false;
            s_spin.textEntryValue = static_cast<double>(*v);
            if constexpr (isInt)
                snprintf(s_spin.editBuf, sizeof(s_spin.editBuf), "%d", static_cast<int>(*v));
            else
                snprintf(s_spin.editBuf, sizeof(s_spin.editBuf), "%.6g", static_cast<double>(*v));
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(w);
        const bool entered = ImGui::InputText(
            id, s_spin.editBuf, sizeof(s_spin.editBuf),
            ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_EnterReturnsTrue);
        const ImGuiID inputId = ImGui::GetItemID();
        const bool escPressed = ImGui::IsItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape);
        const bool editedOnExit = ImGui::IsItemDeactivatedAfterEdit() &&
                                  static_cast<double>(*v) == s_spin.textEntryValue;
        const bool deactivated = ImGui::IsItemDeactivated();

        if (escPressed)
        {
            s_spin.textModeId = 0;
        }
        else if (entered || editedOnExit)
        {
            double parsed = 0.0;
            if (ParseNumericInput(s_spin.editBuf, parsed))
            {
                const double lo = static_cast<double>(vMin);
                const double hi = static_cast<double>(vMax);
                const double clamped = lo < hi ? std::clamp(parsed, lo, hi) : parsed;
                T nextVal{};
                if constexpr (isInt)
                {
                    const long long rounded = std::llround(clamped);
                    nextVal = lo < hi
                        ? static_cast<T>(std::clamp<long long>(rounded, vMin, vMax))
                        : static_cast<T>(rounded);
                }
                else
                {
                    nextVal = static_cast<T>(clamped);
                }
                if (*v != nextVal)
                {
                    *v = nextVal;
                    changed = true;
                    ImGui::MarkItemEdited(inputId);
                }
            }
            s_spin.textModeId = 0;
        }
        else if (deactivated)
        {
            s_spin.textModeId = 0;
        }
        return changed;
    }

    ImGui::InvisibleButton(id, { w, h });
    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 mx = ImGui::GetItemRectMax();
    const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    const bool hovered  = !disabled && ImGui::IsItemHovered();
    const bool active   = !disabled && ImGui::IsItemActive();

    if (!disabled && ImGui::IsItemActivated())
    {
        s_spin.activeId        = widgetId;
        s_spin.isDragging      = false;
        s_spin.distanceDragged = 0.0f;
        s_spin.preDragValue    = static_cast<double>(*v);
        s_spin.internalValue   = s_spin.preDragValue;
    }

    if (active && s_spin.activeId == widgetId)
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (!s_spin.isDragging)
        {
            s_spin.distanceDragged += std::fabs(io.MouseDelta.x);
            if (s_spin.distanceDragged >= 4.0f)
                s_spin.isDragging = true;
        }
        if (s_spin.isDragging)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_Escape))
            {
                const T restored = static_cast<T>(s_spin.preDragValue);
                if (*v != restored)
                {
                    *v = restored;
                    changed = true;
                    ImGui::MarkItemEdited(widgetId);
                }
                s_spin.internalValue = s_spin.preDragValue;
                s_spin.isDragging    = false;
                s_spin.activeId      = 0;
                ImGui::ClearActiveID();
            }
            else if (io.MouseDelta.x != 0.0f && (!isSlider || hasBounds))
            {
                double mult = 1.0;
                if (io.KeyShift)
                    mult = io.KeyAlt ? 100.0 : 10.0;
                else if (io.KeyCtrl || io.KeyAlt)
                    mult = (io.KeyCtrl && io.KeyAlt) ? 0.01 : 0.1;

                if (isSlider)
                {
                    const double sliderW = static_cast<double>((std::max)(w, 100.0f));
                    const double dragTravel = isInt ? (std::max)(sliderW * 2.5, 450.0)
                                                    : (std::max)(sliderW * 4.5, 900.0);
                    double px = ValueToFraction(s_spin.internalValue,
                                                static_cast<double>(vMin),
                                                static_cast<double>(vMax), isLog) * dragTravel;
                    px = std::clamp(px + static_cast<double>(io.MouseDelta.x) * mult, 0.0, dragTravel);
                    s_spin.internalValue = FractionToValue(px / dragTravel,
                                                           static_cast<double>(vMin),
                                                           static_cast<double>(vMax), isLog);
                }
                else
                {
                    const double defaultSpeed = isInt ? 0.2 : 0.01;
                    const double rawSpeed = speed > 0.0f ? static_cast<double>(speed) : defaultSpeed;
                    const double sensitivity = isInt ? 0.35 : 0.15;
                    s_spin.internalValue += static_cast<double>(io.MouseDelta.x) * rawSpeed * sensitivity * mult;
                    if (hasBounds)
                        s_spin.internalValue = std::clamp(s_spin.internalValue,
                                                          static_cast<double>(vMin),
                                                          static_cast<double>(vMax));
                }

                T nextVal{};
                if constexpr (isInt)
                {
                    const long long rounded = std::llround(s_spin.internalValue);
                    nextVal = hasBounds
                        ? static_cast<T>(std::clamp<long long>(rounded, vMin, vMax))
                        : static_cast<T>(rounded);
                }
                else
                {
                    nextVal = static_cast<T>(s_spin.internalValue);
                }
                if (*v != nextVal)
                {
                    *v = nextVal;
                    changed = true;
                    ImGui::MarkItemEdited(widgetId);
                }
            }
        }
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }

    if (ImGui::IsItemDeactivated() && s_spin.activeId == widgetId)
    {
        if (!s_spin.isDragging && !disabled)
        {
            s_spin.textModeId      = widgetId;
            s_spin.justEnteredText = true;
        }
        s_spin.isDragging = false;
        s_spin.activeId   = 0;
    }
    else if (hovered)
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }

    const ImGuiStyle& style = ImGui::GetStyle();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float rounding = style.FrameRounding;
    const bool draggingThis = (s_spin.activeId == widgetId && s_spin.isDragging);

    const ImVec4 bgVec = isSlider
        ? ImGui::GetStyleColorVec4(ImGuiCol_FrameBg)
        : (draggingThis ? ImVec4(0.102f, 0.235f, 0.392f, 1.0f)
         : hovered      ? ImVec4(0.185f, 0.190f, 0.215f, 1.0f)
                        : ImVec4(0.145f, 0.145f, 0.165f, 1.0f));
    dl->AddRectFilled(mn, mx, ImGui::GetColorU32(bgVec), rounding);

    if (isSlider)
    {
        const float fraction = static_cast<float>(ValueToFraction(
            static_cast<double>(*v), static_cast<double>(vMin), static_cast<double>(vMax), isLog));
        const float innerW = (std::max)(0.0f, (mx.x - mn.x) - 2.0f);
        const float fillW  = innerW * fraction;
        if (fillW > 0.5f)
        {
            const ImVec4 fillVec = draggingThis ? ImVec4(0.102f, 0.455f, 0.847f, 0.85f)
                                 : hovered      ? ImVec4(0.24f,  0.34f,  0.46f,  0.75f)
                                                : ImVec4(0.22f,  0.22f,  0.25f,  0.75f);
            const ImVec2 fMin = { mn.x + 1.0f, mn.y + 1.0f };
            const ImVec2 fMax = { mx.x - 1.0f, mx.y - 1.0f };
            dl->PushClipRect(fMin, { fMin.x + fillW, fMax.y }, true);
            dl->AddRectFilled(fMin, fMax, ImGui::GetColorU32(fillVec), (std::max)(0.0f, rounding - 1.0f));
            dl->PopClipRect();
        }
    }

    if (colorMarker != 0)
    {
        dl->PushClipRect(mn, { (std::min)(mx.x, mn.x + 3.5f), mx.y }, true);
        dl->AddRectFilled(mn, mx, ImGui::GetColorU32(colorMarker), rounding);
        dl->PopClipRect();
    }

    const ImVec4 borderVec = draggingThis ? ImVec4(0.149f, 0.502f, 0.922f, 1.0f)
                           : hovered      ? ImVec4(0.35f,  0.35f,  0.38f,  1.0f)
                                          : ImVec4(0.22f,  0.22f,  0.24f,  1.0f);
    dl->AddRect(mn, mx, ImGui::GetColorU32(borderVec), rounding);

    char labelBuf[128];
    snprintf(labelBuf, sizeof(labelBuf), fmt, *v);
    const ImVec2 textSz = ImGui::CalcTextSize(labelBuf);
    const float textPadL = colorMarker != 0 ? 3.5f : 0.0f;
    const ImVec2 textPos = {
        mn.x + textPadL + (((mx.x - mn.x) - textPadL) - textSz.x) * 0.5f,
        mn.y + ((mx.y - mn.y) - textSz.y) * 0.5f
    };
    dl->PushClipRect(mn, mx, true);
    dl->AddText(textPos, ImGui::GetColorU32(ImGuiCol_Text), labelBuf);
    dl->PopClipRect();

    return changed;
}

} // namespace

bool SliderFloat(const char* id, float* value, float vMin, float vMax,
                 const char* format, ImGuiSliderFlags flags, float width)
{
    return SpinBoxImpl(id, value, vMin, vMax, 0.0f, true, format, flags, width, 0);
}

bool SliderInt(const char* id, int* value, int vMin, int vMax,
               const char* format, ImGuiSliderFlags flags, float width)
{
    return SpinBoxImpl(id, value, vMin, vMax, 0.0f, true, format, flags, width, 0);
}

bool DragFloat(const char* id, float* value, float speed, float vMin, float vMax,
               const char* format, ImGuiSliderFlags flags, float width, ImU32 colorMarker)
{
    return SpinBoxImpl(id, value, vMin, vMax, speed, false, format, flags, width, colorMarker);
}

bool DragInt(const char* id, int* value, float speed, int vMin, int vMax,
             const char* format, ImGuiSliderFlags flags, float width)
{
    return SpinBoxImpl(id, value, vMin, vMax, speed, false, format, flags, width, 0);
}

bool MenuItem(const char* icon, const char* label, const char* shortcut,
              bool selected, bool enabled, ImU32 iconColor)
{
    if (!icon || iconColor == 0)
        return ImGui::MenuItemEx(label, icon, shortcut, selected, enabled);
    // Reserve the standard icon column, then draw the tinted glyph in it.
    const bool clicked = ImGui::MenuItemEx(label, "    ", shortcut, selected, enabled);
    const ImVec2 mn = ImGui::GetItemRectMin();
    const ImVec2 sz = ImGui::CalcTextSize(icon);
    const ImU32 col = enabled ? ImGui::GetColorU32(iconColor)
                              : ImGui::GetColorU32(ImGuiCol_Text);
    ImGui::GetWindowDrawList()->AddText(
        { mn.x, mn.y + (ImGui::GetItemRectSize().y - sz.y) * 0.5f }, col, icon);
    return clicked;
}

bool MenuSliderFloat(const char* label, float* value, float min, float max,
                     const char* format, ImGuiSliderFlags flags,
                     float labelWidth, float controlWidth)
{
    ImGui::PushID(label);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(ImGui::GetCursorStartPos().x + labelWidth);
    ImGui::SetNextItemWidth(controlWidth);
    const bool changed = SliderFloat("##v", value, min, max, format, flags);
    ImGui::PopID();
    return changed;
}

bool MenuDragFloat(const char* label, float* value, float speed, float min, float max,
                   const char* format, ImGuiSliderFlags flags,
                   float labelWidth, float controlWidth)
{
    ImGui::PushID(label);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(ImGui::GetCursorStartPos().x + labelWidth);
    ImGui::SetNextItemWidth(controlWidth);
    const bool changed = DragFloat("##v", value, speed, min, max, format, flags);
    ImGui::PopID();
    return changed;
}

void MenuHint(const char* text, float wrapWidth)
{
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrapWidth);
    ImGui::TextDisabled("%s", text);
    ImGui::PopTextWrapPos();
}

const char* KindIcon(Selection::Kind kind)
{
    using Kind = Selection::Kind;
    switch (kind)
    {
    case Kind::World:           return ICON_MD_PUBLIC;
    case Kind::Camera:          return ICON_MD_VIDEOCAM;
    case Kind::Sun:             return ICON_MD_WB_SUNNY;
    case Kind::SpotLight:       return ICON_MD_HIGHLIGHT;
    case Kind::PointLight:      return ICON_MD_LIGHTBULB_OUTLINE;
    case Kind::Mesh:            return ICON_MD_CATEGORY;
    case Kind::Object:          return ICON_MD_PANORAMA_FISH_EYE;
    case Kind::Emitter:         return ICON_MD_GRAIN;
    case Kind::Empty:           return ICON_MD_MY_LOCATION;
    case Kind::Actor:           return ICON_MD_VIEW_IN_AR;
    case Kind::ActorPart:       return ICON_MD_VIEW_IN_AR;
    case Kind::ReflectionProbe: return ICON_MD_BLUR_ON;
    case Kind::Decal:           return ICON_MD_IMAGE;
    default:                    return ICON_MD_INSERT_DRIVE_FILE;
    }
}

ImU32 KindColor(Selection::Kind kind)
{
    using Kind = Selection::Kind;
    switch (kind)
    {
    case Kind::World:           return IM_COL32(120, 190, 255, 255);
    case Kind::Camera:          return IM_COL32(190, 190, 200, 255);
    case Kind::Sun:             return IM_COL32(255, 210, 90, 255);
    case Kind::SpotLight:       return IM_COL32(255, 190, 110, 255);
    case Kind::PointLight:      return IM_COL32(255, 170, 80, 255);
    case Kind::Mesh:            return IM_COL32(140, 200, 160, 255);
    case Kind::Object:          return IM_COL32(150, 210, 220, 255);
    case Kind::Emitter:         return IM_COL32(210, 150, 255, 255);
    case Kind::Empty:           return IM_COL32(200, 200, 200, 255);
    case Kind::Actor:           return IM_COL32(255, 200, 120, 255);
    case Kind::ActorPart:       return IM_COL32(255, 200, 120, 255);
    case Kind::ReflectionProbe: return IM_COL32(120, 220, 200, 255);
    case Kind::Decal:           return IM_COL32(240, 140, 170, 255);
    default:                    return IM_COL32(200, 200, 200, 255);
    }
}

} // namespace Editor::Widgets
