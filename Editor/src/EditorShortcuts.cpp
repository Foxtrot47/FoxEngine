#include "EditorShortcuts.h"
#include <imgui.h>

namespace Editor {
namespace {

struct Binding
{
    const char* keys;
    const char* action;
};

struct Category
{
    const char*    name;
    const Binding* bindings;
    int            count;
};

constexpr Binding k_file[] = {
    { "Ctrl+N", "New scene" },
    { "Ctrl+S", "Save scene" },
    { "Ctrl+Shift+S", "Save scene as" },
};

constexpr Binding k_edit[] = {
    { "Ctrl+Z", "Undo" },
    { "Ctrl+Y / Ctrl+Shift+Z", "Redo" },
    { "Ctrl+D", "Duplicate selection" },
    { "Delete", "Delete selection" },
    { "F2", "Rename the primary selection" },
    { "Ctrl+A", "Select all" },
    { "Esc", "Deselect" },
    { "H", "Hide selected" },
    { "Ctrl+H", "Unhide all" },
    { "End", "Snap selection to floor" },
    { "Ctrl+B", "Bring selection to view" },
    { "Ctrl+Shift+B", "Align primary selection with view" },
    { "F", "Focus the selection" },
};

constexpr Binding k_selection[] = {
    { "LMB click", "Select (replace)" },
    { "Ctrl+LMB click", "Toggle in selection" },
    { "Shift+LMB click", "Add to selection" },
    { "LMB click on empty space", "Clear the selection" },
    { "LMB drag (orthographic)", "Marquee select" },
    { "Ctrl+Alt+LMB drag (perspective)", "Marquee select" },
    { "Shift + marquee", "Add the marquee to the selection" },
    { "Ctrl + marquee (orthographic)", "Remove the marquee from the selection" },
    { "Alt + gizmo drag", "Duplicate and move the copies" },
};

constexpr Binding k_transform[] = {
    { "Q", "Select tool (no gizmo)" },
    { "W", "Move tool" },
    { "E", "Rotate tool" },
    { "R", "Scale tool" },
    { "Space", "Cycle transform tools" },
};

constexpr Binding k_viewport[] = {
    { "G", "Toggle game view (hide editor helpers)" },
    { "F11", "Toggle immersive viewport" },
    { "Ctrl+R", "Toggle realtime" },
    { "Alt+G", "Perspective view" },
    { "Alt+J / Alt+Shift+J", "Top / bottom view" },
    { "Alt+H / Alt+Shift+H", "Front / back view" },
    { "Alt+K / Alt+Shift+K", "Left / right view" },
};

constexpr Binding k_navigation[] = {
    { "RMB + WASD", "Fly forward / left / back / right" },
    { "RMB + Q / E", "Fly down / up" },
    { "RMB + wheel", "Change camera speed" },
    { "RMB + Z / C", "Change field of view" },
    { "Shift (while flying)", "Move faster" },
    { "LMB drag (perspective)", "Move forward/back and turn" },
    { "LMB+RMB / MMB drag", "Pan" },
    { "Alt+LMB drag", "Orbit" },
    { "Alt+RMB drag", "Dolly" },
    { "Mouse wheel", "Zoom" },
    { "RMB / MMB drag (orthographic)", "Pan" },
    { "LMB+RMB drag (orthographic)", "Zoom" },
};

constexpr Binding k_play[] = {
    { "F5", "Play / stop" },
    { "Shift+F1", "Release game input focus" },
};

constexpr Binding k_tools[] = {
    { "Ctrl+Alt+F11", "Build and reload C++" },
};

constexpr Category k_categories[] = {
    { "File", k_file, IM_ARRAYSIZE(k_file) },
    { "Edit", k_edit, IM_ARRAYSIZE(k_edit) },
    { "Selection", k_selection, IM_ARRAYSIZE(k_selection) },
    { "Transform Tools", k_transform, IM_ARRAYSIZE(k_transform) },
    { "Viewport", k_viewport, IM_ARRAYSIZE(k_viewport) },
    { "Camera Navigation", k_navigation, IM_ARRAYSIZE(k_navigation) },
    { "Play", k_play, IM_ARRAYSIZE(k_play) },
    { "Tools", k_tools, IM_ARRAYSIZE(k_tools) },
};

} // namespace

void DrawShortcutsWindow(bool& open)
{
    if (!open)
        return;
    ImGui::SetNextWindowSize({ 560.0f, 600.0f }, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_FirstUseEver,
                            { 0.5f, 0.5f });
    if (!ImGui::Begin("Keyboard Shortcuts", &open, ImGuiWindowFlags_NoDocking))
    {
        ImGui::End();
        return;
    }
    static ImGuiTextFilter filter;
    filter.Draw("##filter", -FLT_MIN);
    if (ImGui::BeginTable("##shortcuts", 2,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                          ImGuiTableFlags_ScrollY))
    {
        ImGui::TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthFixed, 230.0f);
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch);
        for (const Category& category : k_categories)
        {
            bool headerShown = false;
            for (int i = 0; i < category.count; ++i)
            {
                const Binding& binding = category.bindings[i];
                if (!filter.PassFilter(binding.keys) && !filter.PassFilter(binding.action))
                    continue;
                if (!headerShown)
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::SeparatorText(category.name);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::Dummy({ 0.0f, ImGui::GetTextLineHeight() });
                    headerShown = true;
                }
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextColored(ImVec4(0.55f, 0.75f, 1.0f, 1.0f), "%s", binding.keys);
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(binding.action);
            }
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

} // namespace Editor
