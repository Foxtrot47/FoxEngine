#pragma once
#include <cstdint>
#include "EditorCamera.h"
#include "EditorGizmo.h"
#include "EditorViewportDraw.h"

namespace SE { struct CameraComponent; class ForwardPipeline; class SceneRuntime; }
namespace Editor {

struct ViewportOptions
{
    bool showStats = false;
    bool showAxes = true;
    bool gameView = false;  // G: hide every editor helper (show flags, gizmo, icons)
    bool realtime = true;
    bool immersive = false;
    ShowFlags show;
};

// Play/Stop state shown at the left of the toolbar.
struct PlayControls
{
    bool     playing = false;          // a play session is active
    bool     canToggle = true;         // false while a play transition loads
    uint32_t errorCount = 0;           // script errors of the play session
    const char* title = nullptr;       // game-set window title (fox.window.set_title)
    bool     toggleRequested = false;  // out: Play/Stop was clicked
};

// Draw before the viewport image: toolbar controls never overlap picking.
// Play/Stop lives in the main toolbar; play.playing hides the editor camera
// and transform tools, leaving the view menus. scene supplies the
// SceneRuntime::showColliders toggle of the Show menu.
void DrawViewportToolbar(EditorCamera& camera, SE::CameraComponent& component,
                         GizmoOp& operation, GizmoSettings& gizmo, ViewportOptions& options,
                         SE::ForwardPipeline& pipeline, SE::SceneRuntime& scene, PlayControls& play);
void DrawOrthographicGrid(const SE::CameraComponent& camera, ImVec2 min, ImVec2 max);
void DrawOrientationAxes(const SE::CameraComponent& camera, ImVec2 min, ImVec2 max);
const char* ViewModeLabel(EditorCamera::ViewMode mode);
} // namespace Editor
