#include "EditorShowMenu.h"
#include "EditorViewportToolbar.h"
#include "EditorWidgets.h"
#include "Engine/Scene/SceneExtension.h"
#include "Engine/Scene/SceneRuntime.h"
#include <imgui.h>

namespace Editor {

void DrawShowFlagMenuItems(ViewportOptions& options, SE::SceneRuntime& scene)
{
    ShowFlags& show = options.show;
    // Several flags are usually toggled in a row (UE keeps the menu open).
    ImGui::PushItemFlag(ImGuiItemFlags_AutoClosePopups, false);
    Widgets::MenuSection("General");
    ImGui::MenuItem("Grid", nullptr, &show.grid);
    ImGui::MenuItem("Icons", nullptr, &show.icons);
    ImGui::MenuItem("Selection Outline", nullptr, &show.selectionOutline);
    ImGui::MenuItem("Pivot", nullptr, &show.pivot);
    ImGui::MenuItem("Bounds", nullptr, &show.bounds);
    ImGui::MenuItem("Orientation Axes", nullptr, &options.showAxes);
    ImGui::MenuItem("Statistics", nullptr, &options.showStats);
    Widgets::MenuSection("Lights");
    ImGui::MenuItem("Light Radius", nullptr, &show.lightRadius);
    ImGui::MenuItem("Light Cones", nullptr, &show.lightCones);
    Widgets::MenuSection("Effects");
    ImGui::MenuItem("Particle Shapes", nullptr, &show.particleShapes);
    ImGui::MenuItem("Reflection Probes", nullptr, &show.reflectionProbes);
    using RayView = SE::SceneRuntime::RayView;
    const auto rayItem = [&](const char* label, RayView view) {
        if (ImGui::MenuItem(label, nullptr, scene.rayView == view, scene.RayTracingSupported()))
            scene.rayView = scene.rayView == view ? RayView::Off : view;
    };
    rayItem("Ray Tracing Scene", RayView::Scene);
    rayItem("Path Traced Reference", RayView::Reference);
    Widgets::MenuSection("Actors");
    ImGui::MenuItem("Actor Components", nullptr, &show.actorComponents);
    ImGui::MenuItem("Empties", nullptr, &show.empties);
    Widgets::MenuSection("Physics");
    ImGui::MenuItem("Collision", nullptr, &scene.showColliders);
    ImGui::MenuItem("Physics Floor", nullptr, &show.physicsFloor);
    ImGui::MenuItem("Character Spawn", nullptr, &show.characterSpawn);
    if (SE::SceneExtension* game = scene.GetExtension())
        if (const std::vector<SE::ViewToggle> toggles = game->ViewToggles(); !toggles.empty())
        {
            Widgets::MenuSection("Game");
            for (const SE::ViewToggle& toggle : toggles)
                ImGui::MenuItem(toggle.label, nullptr, toggle.value);
        }
    Widgets::MenuSeparator();
    ImGui::MenuItem("Game View", "G", &options.gameView);
    ImGui::MenuItem("Realtime", "Ctrl+R", &options.realtime);
    ImGui::MenuItem("Immersive", "F11", &options.immersive);
    ImGui::PopItemFlag();
}

} // namespace Editor
