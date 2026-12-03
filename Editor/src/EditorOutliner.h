#pragma once
#include <DirectXMath.h>
#include <string>
#include "EditorSelection.h"

namespace SE {
class SceneRuntime;
}

namespace Editor {

class UndoStack;
class ScriptCatalog;

// Scene tree: camera, lights, meshes, JSON objects, particle emitters,
// empties and actors. Clicking a row updates the selection; the Add button
// spawns entities (and actors of the project's fox.actor classes) at
// spawnPos and rows offer right-click Rename / Duplicate / Delete, all
// recorded on the undo stack. While playing rows stay selectable but
// nothing can be edited.
void DrawOutlinerPanel(SE::SceneRuntime& scene, Selection& sel, UndoStack& undo,
                       const DirectX::XMFLOAT3& spawnPos, const DirectX::XMFLOAT3& cameraEye,
                       const DirectX::XMFLOAT3& cameraForward, ScriptCatalog& scripts,
                       bool playing);

// Starts inline outliner rename for the selection when its name is editable.
void RequestRenameSelection(SE::SceneRuntime& scene, const Selection& sel);

// Persisted display-name storage for the entity, or nullptr when the
// kind has no editable name (or the index is stale).
std::string* EntityName(SE::SceneRuntime& scene, Selection::Kind kind, int index);

// Undoable rename. False when the entity has no editable name; an
// unchanged name succeeds without an undo entry.
bool RenameEntity(SE::SceneRuntime& scene, UndoStack& undo, Selection target,
                  const std::string& name);

} // namespace Editor
