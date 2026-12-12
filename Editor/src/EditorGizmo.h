#pragma once
#include <vector>
#include <DirectXMath.h>
#include <imgui.h>
#include "EditorSelection.h"
#include "EditorUndo.h"

namespace SE {
class SceneRuntime;
}

namespace Editor {

// Gizmo operation selected via Q/W/E/R (UE bindings).
enum class GizmoOp { None, Translate, Rotate, Scale };

struct GizmoSettings
{
    bool localSpace = false;
    bool translationSnap = false;
    bool rotationSnap = false;
    bool scaleSnap = false;
    float translationStep = 1.0f; // engine world units, not Unreal centimetres
    float rotationStep = 15.0f;   // degrees
    float scaleStep = 0.1f;       // additive scale factor
};

// World-space TRS of an editable entity. Point targets (point lights,
// emitters, objects) use position only; spot lights use position and
// rotation (pitch/yaw of their direction); reflection probes use position
// and scale (their half extents).
struct TransformSnapshot
{
    DirectX::XMFLOAT3 position = { 0, 0, 0 };
    DirectX::XMFLOAT3 euler    = { 0, 0, 0 };
    DirectX::XMFLOAT3 scale    = { 1, 1, 1 };
};

// Meshes, empties and actors carry rotation and scale.
bool HasFullTransform(Selection::Kind kind);
// Gizmo operations the kind supports (Translate always when it has a position).
bool SupportsGizmoOp(Selection::Kind kind, GizmoOp op);
// False for selections without a position (None, World, Camera, Sun, stale index).
bool CaptureTransform(SE::SceneRuntime& scene, const Selection& sel, TransformSnapshot& out);
// Writes the runtime and level-definition transform (mesh colliders keep their load pose).
void ApplyTransform(SE::SceneRuntime& scene, const Selection& sel, const TransformSnapshot& s);
// Pushes a "Transform" undo entry unless before == after.
void PushTransformUndo(SE::SceneRuntime& scene, UndoStack& undo, Selection sel,
                       const TransformSnapshot& before, const TransformSnapshot& after);

// Moves the selection to `position`: the primary lands on it and the other
// selected entities keep their offsets to it (rotation and scale kept). One
// undo entry.
bool BringSelectionToView(SE::SceneRuntime& scene, const SelectionSet& sel,
                          UndoStack& undo, const DirectX::XMFLOAT3& position);
// Moves the primary selection to `eye` and aligns its forward (+Z) / spot
// direction with `forward`, with undo.
bool AlignSelectionWithView(SE::SceneRuntime& scene, const Selection& sel,
                            UndoStack& undo, const DirectX::XMFLOAT3& eye,
                            const DirectX::XMFLOAT3& forward);
// UE End: drops every selected entity straight down onto the first surface
// below it (physics colliders, then mesh bounds, then the physics floor).
// Meshes and actors rest their bounds' bottom on the surface. One undo entry;
// false when nothing moved.
bool SnapSelectionToFloor(SE::SceneRuntime& scene, const SelectionSet& sel, UndoStack& undo);

// Draws an ImGuizmo manipulator at the primary selection into the viewport
// image rect and applies the same delta to every selected entity (one undo
// entry per drag). Alt at drag start duplicates the selection first (UE
// Alt+drag) and manipulates the copies, so sel may change. Returns true while
// the gizmo is hovered or actively used, which blocks click picking.
bool DrawGizmo(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
               GizmoOp op, const GizmoSettings& settings,
               ImVec2 imageMin, ImVec2 imageMax);
// True while a gizmo drag is in progress.
bool IsGizmoDragging();

// Ray-picks meshes, actors, shapes, lights, emitters and probes through the
// viewport pixel under mousePos. Returns a None selection when nothing is hit.
// Hidden entities are skipped.
Selection PickScene(SE::SceneRuntime& scene, ImVec2 imageMin, ImVec2 imageMax,
                    ImVec2 mousePos);
// Marquee selection: every visible entity whose projected world bounds (or
// position, for point targets) overlap the screen rect [rectMin, rectMax].
std::vector<Selection> PickSceneRect(SE::SceneRuntime& scene, ImVec2 imageMin, ImVec2 imageMax,
                                     ImVec2 rectMin, ImVec2 rectMax);
// World point under mousePos: the nearest physics hit, else mesh bounds, else
// the y = 0 ground plane. False when the ray hits nothing (e.g. sky above
// the horizon).
bool RaycastViewport(SE::SceneRuntime& scene, ImVec2 imageMin, ImVec2 imageMax,
                     ImVec2 mousePos, DirectX::XMFLOAT3& outPoint);

// World-space framing sphere of the entity (for F focus). Returns false
// for selections without a focusable position (None, Camera, Sun).
bool GetSelectionBounds(SE::SceneRuntime& scene, const Selection& sel,
                        DirectX::XMFLOAT3& outCenter, float& outRadius);
// Union over every selected entity.
bool GetSelectionBounds(SE::SceneRuntime& scene, const SelectionSet& sel,
                        DirectX::XMFLOAT3& outCenter, float& outRadius);
// World AABB of the entity (mesh/actor parts bounds, shape extents, probe
// box, or a small box around point targets). False without a position.
bool GetEntityWorldBounds(SE::SceneRuntime& scene, const Selection& sel,
                          DirectX::XMFLOAT3& outMin, DirectX::XMFLOAT3& outMax);

} // namespace Editor
