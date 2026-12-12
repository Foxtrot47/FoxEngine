#include "EditorViewportToolbar.h"
#include "EditorIcons.h"
#include "EditorShowMenu.h"
#include "EditorWidgets.h"
#include "Engine/Scene/Camera/CameraComponent.h"
#include "Engine/Renderer/ForwardPipeline.h"
#include <cmath>
#include <algorithm>
#include <cstdio>

namespace Editor {
namespace {
using VM = EditorCamera::ViewMode;
struct ViewEntry { VM mode; const char* label; const char* shortcut; };
constexpr ViewEntry k_views[] = {
    { VM::Perspective, "Perspective", "Alt+G" },
    { VM::Top, "Top", "Alt+J" }, { VM::Bottom, "Bottom", "Alt+Shift+J" },
    { VM::Front, "Front", "Alt+H" }, { VM::Back, "Back", "Alt+Shift+H" },
    { VM::Left, "Left", "Alt+K" }, { VM::Right, "Right", "Alt+Shift+K" },
    { VM::Isometric, "Isometric", nullptr }, { VM::Orthographic, "Orthographic", nullptr }
};

constexpr float k_translationSteps[] = { 0.01f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f, 5.0f, 10.0f, 50.0f, 100.0f };
constexpr float k_rotationSteps[] = { 1.0f, 5.0f, 10.0f, 15.0f, 22.5f, 30.0f, 45.0f, 90.0f };
constexpr float k_scaleSteps[] = { 0.01f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f };
constexpr float k_minCameraSpeed = 0.2f; // EditorCamera clamps wheel speed changes to this range
constexpr float k_maxCameraSpeed = 400.0f;

struct SnapSpec
{
    const char*  id;
    const char*  icon;
    const char*  name;
    const char*  unit;
    const float* values;
    int          count;
};
constexpr SnapSpec k_moveSnap   = { "moveSnap", ICON_MD_GRID_ON, "Grid snap", "",
                                    k_translationSteps, IM_ARRAYSIZE(k_translationSteps) };
constexpr SnapSpec k_rotateSnap = { "rotateSnap", ICON_MD_ROTATE_RIGHT, "Rotation snap", "\xC2\xB0",
                                    k_rotationSteps, IM_ARRAYSIZE(k_rotationSteps) };
constexpr SnapSpec k_scaleSnap  = { "scaleSnap", ICON_MD_ASPECT_RATIO, "Scale snap", "",
                                    k_scaleSteps, IM_ARRAYSIZE(k_scaleSteps) };

void DrawViewModeMenu(EditorCamera& camera, SE::CameraComponent& component, bool playing)
{
    char label[64];
    snprintf(label, sizeof(label), "%s %s###viewMode",
             component.orthographic ? ICON_MD_GRID_ON : ICON_MD_VIDEOCAM,
             ViewModeLabel(camera.GetViewMode()));
    if (!Widgets::BeginMenu(label)) return;
    // The game owns the camera while playing.
    ImGui::BeginDisabled(playing);
    Widgets::MenuSection("Perspective");
    for (const auto& entry : k_views)
    {
        if (entry.mode == VM::Top)
            Widgets::MenuSection("Orthographic");
        if (ImGui::MenuItem(entry.label, entry.shortcut, camera.GetViewMode() == entry.mode))
            camera.SetViewMode(entry.mode, component);
    }
    Widgets::MenuSection("Camera");
    if (component.orthographic)
        Widgets::MenuDragFloat("View height", &component.orthoHeight, 0.1f, 0.05f, 100000.0f, "%.2f");
    else
        Widgets::MenuSliderFloat("Field of view", &component.fovDeg, 20.0f, 120.0f, "%.0f\xC2\xB0");
    Widgets::MenuSliderFloat("Speed", &camera.moveSpeed, k_minCameraSpeed, k_maxCameraSpeed, "%.1f",
                             ImGuiSliderFlags_Logarithmic);
    Widgets::MenuSliderFloat("Sensitivity", &camera.sensitivity, 0.05f, 0.5f, "%.2f");
    ImGui::EndDisabled();
    Widgets::MenuSection("Navigation");
    Widgets::MenuHint("Perspective: RMB + WASD/QE fly, RMB + wheel speed, LMB drag walk");
    Widgets::MenuHint("Orthographic: RMB/MMB pan, LMB+RMB or wheel zoom, LMB drag marquee");
    Widgets::MenuHint("Alt+LMB orbit | Alt+RMB dolly | MMB pan | F frame selection");
    Widgets::EndMenu();
}

void DrawShadingMenu(SE::ForwardPipeline& pipeline)
{
    using Shading = SE::ForwardPipeline::ViewShading;
    static constexpr const char* labels[] = { "Lit", "Unlit", "Wireframe" };
    static constexpr const char* icons[] = { ICON_MD_WB_SUNNY, ICON_MD_BRIGHTNESS_7, ICON_MD_VIEW_IN_AR };
    const int current = static_cast<int>(pipeline.viewShading);
    char label[48];
    snprintf(label, sizeof(label), "%s %s###shading", icons[current], labels[current]);
    if (!Widgets::BeginMenu(label)) return;
    for (int i = 0; i < 3; ++i)
    {
        if (Widgets::MenuItem(icons[i], labels[i], nullptr, current == i))
            pipeline.viewShading = static_cast<Shading>(i);
    }
    Widgets::MenuSeparator();
    Widgets::MenuHint("Viewport only; scene materials are unchanged.", 210.0f);
    Widgets::MenuHint("Orthographic: perspective-only fog, SSAO and FSR omitted.", 210.0f);
    Widgets::EndMenu();
}

void DrawShowMenu(ViewportOptions& options, SE::SceneRuntime& scene)
{
    if (!Widgets::BeginMenu(ICON_MD_VISIBILITY " Show###show")) return;
    DrawShowFlagMenuItems(options, scene);
    Widgets::EndMenu();
}

void ToolIcon(const char* id, const char* icon, const char* tooltip, GizmoOp value, GizmoOp& current)
{
    if (Widgets::IconButton(id, icon, tooltip, current == value))
        current = value;
}

// Icon toggle plus a dropdown of step values (UE viewport snap widgets).
void SnapWidget(const SnapSpec& spec, bool& enabled, float& value)
{
    char tooltip[96];
    snprintf(tooltip, sizeof(tooltip), "%s: %s (click to toggle)", spec.name, enabled ? "on" : "off");
    if (Widgets::IconButton(spec.id, spec.icon, tooltip, enabled))
        enabled = !enabled;
    ImGui::SameLine(0.0f, 0.0f);
    char label[48];
    snprintf(label, sizeof(label), "%g%s###%sStep", value, spec.unit, spec.id);
    if (Widgets::BeginMenu(label))
    {
        for (int i = 0; i < spec.count; ++i)
        {
            char text[32];
            snprintf(text, sizeof(text), "%g%s", spec.values[i], spec.unit);
            if (ImGui::MenuItem(text, nullptr, value == spec.values[i]))
            {
                value = spec.values[i];
                enabled = true;
            }
        }
        Widgets::EndMenu();
    }
    else
    {
        snprintf(tooltip, sizeof(tooltip), "%s step", spec.name);
        Widgets::Tooltip(tooltip);
    }
}

// Checkbox + step combo, for the collapsed Transform menu.
void SnapRow(const SnapSpec& spec, bool& enabled, float& value)
{
    ImGui::PushID(spec.id);
    ImGui::Checkbox(spec.name, &enabled);
    ImGui::SameLine(ImGui::GetCursorStartPos().x + 150.0f);
    char preview[32];
    snprintf(preview, sizeof(preview), "%g%s", value, spec.unit);
    ImGui::SetNextItemWidth(105.0f);
    if (ImGui::BeginCombo("##step", preview))
    {
        for (int i = 0; i < spec.count; ++i)
        {
            char text[32];
            snprintf(text, sizeof(text), "%g%s", spec.values[i], spec.unit);
            if (ImGui::Selectable(text, value == spec.values[i]))
            {
                value = spec.values[i];
                enabled = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
}

void CameraSpeedButton(EditorCamera& camera)
{
    char tooltip[96];
    snprintf(tooltip, sizeof(tooltip), "Camera speed: %.1f units/s\nRMB + wheel changes it while flying",
             camera.moveSpeed);
    if (Widgets::IconButton("cameraSpeed", ICON_MD_SPEED, tooltip))
        ImGui::OpenPopup("##cameraSpeedPopup");
    if (!Widgets::BeginPopup("##cameraSpeedPopup")) return;
    Widgets::MenuSection("Camera Speed");
    ImGui::SetNextItemWidth(200.0f);
    Widgets::SliderFloat("##speed", &camera.moveSpeed, k_minCameraSpeed, k_maxCameraSpeed,
                         "%.1f units/s", ImGuiSliderFlags_Logarithmic);
    Widgets::EndPopup();
}

void DrawTransformGroup(GizmoOp& operation, GizmoSettings& gizmo, EditorCamera& camera)
{
    ToolIcon("select", ICON_MD_NEAR_ME, "Select (Q)", GizmoOp::None, operation);
    ImGui::SameLine(0.0f, 2.0f);
    ToolIcon("move", ICON_MD_OPEN_WITH, "Move (W)", GizmoOp::Translate, operation);
    ImGui::SameLine(0.0f, 2.0f);
    ToolIcon("rotate", ICON_MD_ROTATE_3D, "Rotate (E)", GizmoOp::Rotate, operation);
    ImGui::SameLine(0.0f, 2.0f);
    ToolIcon("scale", ICON_MD_ZOOM_OUT_MAP, "Scale (R)\nSpace cycles the transform tools",
             GizmoOp::Scale, operation);
    Widgets::ToolbarSeparator();
    if (Widgets::IconButton("space", gizmo.localSpace ? ICON_MD_CROP_SQUARE : ICON_MD_LANGUAGE,
                            gizmo.localSpace ? "Local coordinates (click for world)"
                                             : "World coordinates (click for local)"))
        gizmo.localSpace = !gizmo.localSpace;
    Widgets::ToolbarSeparator();
    SnapWidget(k_moveSnap, gizmo.translationSnap, gizmo.translationStep);
    ImGui::SameLine(0.0f, 4.0f);
    SnapWidget(k_rotateSnap, gizmo.rotationSnap, gizmo.rotationStep);
    ImGui::SameLine(0.0f, 4.0f);
    SnapWidget(k_scaleSnap, gizmo.scaleSnap, gizmo.scaleStep);
    Widgets::ToolbarSeparator();
    CameraSpeedButton(camera);
}

// The right-hand group folded into one menu when the viewport is narrow.
void DrawTransformMenu(GizmoOp& operation, GizmoSettings& gizmo, EditorCamera& camera)
{
    if (!Widgets::BeginMenu(ICON_MD_TRANSFORM " Transform###transform")) return;
    struct Tool { const char* icon; const char* label; const char* key; GizmoOp op; };
    static constexpr Tool tools[] = {
        { ICON_MD_NEAR_ME, "Select", "Q", GizmoOp::None },
        { ICON_MD_OPEN_WITH, "Move", "W", GizmoOp::Translate },
        { ICON_MD_ROTATE_3D, "Rotate", "E", GizmoOp::Rotate },
        { ICON_MD_ZOOM_OUT_MAP, "Scale", "R", GizmoOp::Scale },
    };
    for (const Tool& tool : tools)
        if (Widgets::MenuItem(tool.icon, tool.label, tool.key, operation == tool.op))
            operation = tool.op;
    Widgets::MenuSeparator();
    ImGui::MenuItem("Local Coordinates", nullptr, &gizmo.localSpace);
    Widgets::MenuSection("Snapping");
    SnapRow(k_moveSnap, gizmo.translationSnap, gizmo.translationStep);
    SnapRow(k_rotateSnap, gizmo.rotationSnap, gizmo.rotationStep);
    SnapRow(k_scaleSnap, gizmo.scaleSnap, gizmo.scaleStep);
    Widgets::MenuSection("Camera");
    Widgets::MenuSliderFloat("Speed", &camera.moveSpeed, k_minCameraSpeed, k_maxCameraSpeed,
                             "%.1f units/s", ImGuiSliderFlags_Logarithmic);
    Widgets::EndMenu();
}
} // namespace

const char* ViewModeLabel(VM mode)
{
    for (const auto& entry : k_views)
        if (entry.mode == mode) return entry.label;
    return "Perspective";
}

void DrawViewportToolbar(EditorCamera& camera, SE::CameraComponent& component,
                         GizmoOp& operation, GizmoSettings& gizmo, ViewportOptions& options,
                         SE::ForwardPipeline& pipeline, SE::SceneRuntime& scene, PlayControls& play)
{
    if (!ImGui::BeginMenuBar()) return;
    DrawViewModeMenu(camera, component, play.playing);
    DrawShadingMenu(pipeline);
    DrawShowMenu(options, scene);
    if (!play.playing)
    {
        // Right-aligned using last frame's measured width; it only changes
        // with the snap step labels. Too narrow: fold it into one menu.
        static float s_groupWidth = 0.0f;
        const float leftEnd = ImGui::GetCursorPosX();
        const float right = ImGui::GetWindowWidth() - ImGui::GetStyle().ItemSpacing.x;
        if (s_groupWidth > 0.0f && leftEnd + s_groupWidth > right)
            DrawTransformMenu(operation, gizmo, camera);
        else
        {
            const float start = (std::max)(leftEnd, right - s_groupWidth);
            ImGui::SetCursorPosX(start);
            DrawTransformGroup(operation, gizmo, camera);
            s_groupWidth = ImGui::GetCursorPosX() - start;
        }
    }
    ImGui::EndMenuBar();
}

namespace {
void DrawGridLines(float start, float extent, float spacing, float pixelsPerUnit,
                   bool vertical, ImVec2 min, ImVec2 max)
{
    const float first = std::ceil(start / spacing);
    const int count = (std::min)(256, static_cast<int>(std::ceil(extent / spacing)) + 1);
    auto* draw = ImGui::GetWindowDrawList();
    for (int i = 0; i < count; ++i)
    {
        const float coordinate = (first + static_cast<float>(i)) * spacing;
        const float offset = (coordinate - start) * pixelsPerUnit;
        const bool major = std::fabs(std::remainder(first + static_cast<float>(i), 10.0f)) < 0.1f;
        const ImU32 color = major ? IM_COL32(190, 190, 190, 55) : IM_COL32(190, 190, 190, 22);
        if (vertical) draw->AddLine({ min.x + offset, min.y }, { min.x + offset, max.y }, color);
        else draw->AddLine({ min.x, max.y - offset }, { max.x, max.y - offset }, color);
    }
}
}

void DrawOrthographicGrid(const SE::CameraComponent& camera, ImVec2 min, ImVec2 max)
{
    using namespace DirectX;
    if (!camera.orthographic || max.y <= min.y) return;
    const XMVECTOR forward = XMVector3Normalize(XMLoadFloat3(&camera.target) - XMLoadFloat3(&camera.eye));
    const XMVECTOR absolute = XMVectorAbs(forward);
    const float alignment = (std::max)({ XMVectorGetX(absolute), XMVectorGetY(absolute), XMVectorGetZ(absolute) });
    if (alignment < 0.9999f) return; // the drafting grid belongs to axis-aligned views
    const XMVECTOR up = XMLoadFloat3(&camera.up);
    const XMVECTOR right = XMVector3Normalize(XMVector3Cross(up, forward));
    const float height = camera.orthoHeight;
    const float width = height * (max.x - min.x) / (max.y - min.y);
    const float scale = (max.y - min.y) / height;
    const float spacing = powf(10.0f, floorf(log10f(50.0f / scale)));
    const float left = XMVectorGetX(XMVector3Dot(XMLoadFloat3(&camera.eye), right)) - width * 0.5f;
    const float bottom = XMVectorGetX(XMVector3Dot(XMLoadFloat3(&camera.eye), up)) - height * 0.5f;
    ImGui::GetWindowDrawList()->PushClipRect(min, max, true);
    DrawGridLines(left, width, spacing, scale, true, min, max);
    DrawGridLines(bottom, height, spacing, scale, false, min, max);
    ImGui::GetWindowDrawList()->PopClipRect();
}

void DrawOrientationAxes(const SE::CameraComponent& camera, ImVec2 min, ImVec2 max)
{
    using namespace DirectX;
    if (max.x - min.x < 100 || max.y - min.y < 120) return;
    const ImVec2 center = { min.x + 44.0f, max.y - 55.0f };
    struct Axis { XMVECTOR direction; const char* label; ImU32 color; float depth; };
    Axis axes[] = {
        { XMVectorSet(1, 0, 0, 0), "X", IM_COL32(232, 85, 85, 255), 0 },
        { XMVectorSet(0, 1, 0, 0), "Y", IM_COL32(105, 201, 107, 255), 0 },
        { XMVectorSet(0, 0, 1, 0), "Z", IM_COL32(85, 150, 240, 255), 0 }
    };
    for (auto& axis : axes)
    {
        axis.direction = XMVector3TransformNormal(axis.direction, camera.GetViewMatrix());
        axis.depth = XMVectorGetZ(axis.direction);
    }
    std::sort(std::begin(axes), std::end(axes), [](const Axis& a, const Axis& b) { return a.depth > b.depth; });
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddCircleFilled(center, 34.0f, IM_COL32(12, 12, 12, 155));
    for (const auto& axis : axes)
    {
        const ImVec2 tip = { center.x + XMVectorGetX(axis.direction) * 25.0f,
                            center.y - XMVectorGetY(axis.direction) * 25.0f };
        draw->AddLine(center, tip, axis.color, 2.0f);
        draw->AddText({ tip.x + 2, tip.y - 8 }, axis.color, axis.label);
    }
}
} // namespace Editor
