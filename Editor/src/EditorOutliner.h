#pragma once
#include <DirectXMath.h>
#include <imgui.h>
#include <string>
#include "EditorSelection.h"

namespace SE {
class SceneRuntime;
}

namespace Editor {

class UndoStack;
class ScriptCatalog;

// Scene tree (UE World Outliner): the level root with camera and sun, then
// folders per category (Lighting, Geometry, Effects, Markers, Actors) holding
// every entity. Click selects, Ctrl+click toggles, Shift+click selects a
// range, double-click frames the entity (focusRequest). The Add button
// spawns entities (and actors of the project's fox.actor classes) at
// spawnPos; rows offer a context menu (Rename, Duplicate, Delete, Bring to
// View, Align with View, Hide, Select All of Type), all recorded on the
// undo stack. While playing rows stay selectable but nothing can be edited.
void DrawOutlinerPanel(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
                       const DirectX::XMFLOAT3& spawnPos, const DirectX::XMFLOAT3& cameraEye,
                       const DirectX::XMFLOAT3& cameraForward, ScriptCatalog& scripts,
                       bool playing, bool& focusRequest);

// Starts inline outliner rename for the entity when its name is editable.
void RequestRenameSelection(SE::SceneRuntime& scene, const Selection& sel);

// Persisted display-name storage for the entity, or nullptr when the
// kind has no editable name (or the index is stale).
std::string* EntityName(SE::SceneRuntime& scene, Selection::Kind kind, int index);

// Name shown for the entity in the outliner, Details and status bar
// (generated, e.g. "Point Light 2", when the stored name is empty).
std::string EntityDisplayName(SE::SceneRuntime& scene, const Selection& sel);
// Human type label ("Point Light", "Static Mesh", actor class file stem...).
std::string EntityTypeName(SE::SceneRuntime& scene, const Selection& sel);
// Icon glyph and colour for any entity (including actor component parts).
const char* EntityIcon(const SE::SceneRuntime& scene, const Selection& sel);
ImU32       EntityColor(const SE::SceneRuntime& scene, const Selection& sel);

// Undoable rename. False when the entity has no editable name; an
// unchanged name succeeds without an undo entry.
bool RenameEntity(SE::SceneRuntime& scene, UndoStack& undo, Selection target,
                  const std::string& name);

} // namespace Editor
