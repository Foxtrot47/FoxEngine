#pragma once
#include <imgui.h>
#include "EditorSelection.h"

// Small shared ImGui widgets and entity styling used by every editor panel,
// so toolbars, the outliner, Details and viewport icons look alike.
namespace Editor::Widgets {

// Square icon button (a Material icon glyph). active draws the toggled/accent
// style; tooltip (may name a shortcut) shows on hover, also when disabled.
// size 0 = frame height.
bool IconButton(const char* id, const char* icon, const char* tooltip,
                bool active = false, float size = 0.0f);
// Icon followed by a text label, in one button.
bool IconTextButton(const char* icon, const char* label, const char* tooltip = nullptr);
// Tooltip for the last item (shown also when it is disabled).
void Tooltip(const char* text);
// Thin vertical separator between button groups of a horizontal toolbar.
void ToolbarSeparator();

// Styled popup/menu containers matching the editor's Slate theme (padding,
// subtle elevated border and hairline separators).
bool BeginMenu(const char* label, bool enabled = true, const char* icon = nullptr);
void EndMenu();
bool BeginPopup(const char* id, ImGuiWindowFlags flags = 0);
bool BeginPopupContextItem(const char* id = nullptr, ImGuiPopupFlags flags = ImGuiPopupFlags_MouseButtonRight);
void EndPopup();

// Muted section header inside a popup or menu (draws a hairline above when not first).
void MenuSection(const char* label);
// Subtle horizontal separator inside a popup or menu.
void MenuSeparator();
// Menu item with an optional icon (and optional icon tint for entity kind icons).
bool MenuItem(const char* icon, const char* label, const char* shortcut = nullptr,
              bool selected = false, bool enabled = true, ImU32 iconColor = 0);
// UE-style spinboxes: click-and-drag adjusts relatively (never jumps),
// single click enters inline text edit, Ctrl/Alt give 0.1x (Ctrl+Alt 0.01x),
// Shift gives 10x (Shift+Alt 100x), and Esc cancels an active drag.
// SliderFloat/SliderInt draw a range fill bar; DragFloat/DragInt adjust by speed.
bool SliderFloat(const char* id, float* value, float vMin, float vMax,
                 const char* format = "%.3f", ImGuiSliderFlags flags = 0,
                 float width = 0.0f);
bool SliderInt(const char* id, int* value, int vMin, int vMax,
               const char* format = "%d", ImGuiSliderFlags flags = 0,
               float width = 0.0f);
bool DragFloat(const char* id, float* value, float speed = 0.01f,
               float vMin = 0.0f, float vMax = 0.0f,
               const char* format = "%.3f", ImGuiSliderFlags flags = 0,
               float width = 0.0f, ImU32 colorMarker = 0);
bool DragInt(const char* id, int* value, float speed = 0.2f,
             int vMin = 0, int vMax = 0,
             const char* format = "%d", ImGuiSliderFlags flags = 0,
             float width = 0.0f);

// Label-left, control-right rows for numeric controls inside popups/menus.
bool MenuSliderFloat(const char* label, float* value, float min, float max,
                     const char* format = "%.2f", ImGuiSliderFlags flags = 0,
                     float labelWidth = 100.0f, float controlWidth = 155.0f);
bool MenuDragFloat(const char* label, float* value, float speed, float min, float max,
                   const char* format = "%.2f", ImGuiSliderFlags flags = 0,
                   float labelWidth = 100.0f, float controlWidth = 155.0f);
// Wrapped muted helper text inside a popup/menu (keeps popup width compact).
void MenuHint(const char* text, float wrapWidth = 255.0f);

// Material icon glyph and accent colour of an entity kind (outliner rows,
// viewport icons, Details header, status bar).
const char* KindIcon(Selection::Kind kind);
ImU32       KindColor(Selection::Kind kind);

// Editor accent colours (UE: selection orange, focus blue).
inline constexpr ImU32 k_selectionColor = IM_COL32(245, 158, 36, 255);
inline constexpr ImU32 k_accentColor    = IM_COL32(38, 128, 235, 255);

} // namespace Editor::Widgets
