#pragma once
#include <DirectXMath.h>
#include "EditorSelection.h"

namespace SE {
class SceneRuntime;
}

namespace Editor {

class UndoStack;

// Undoable structural scene edits shared by the outliner, hotkeys, gizmo and
// content browser. Undo/redo restores entities at their exact index, so
// index-based entries recorded earlier in the stack stay valid.

// Number of runtime entities of the kind (World/Camera/Sun: 1 with a scene).
int EntityCount(const SE::SceneRuntime& scene, Selection::Kind kind);
// Point light, spot light, mesh, object, emitter, empty, placed (not
// spawned) actor and reflection probe: entities the editor can add, delete
// and duplicate.
bool IsStructural(const SE::SceneRuntime& scene, const Selection& entity);

// An Actor or ActorPart selection whose actor was spawned by a script at
// runtime (not a level placement: not renameable, not structural).
bool IsSpawnedActor(const SE::SceneRuntime& scene, const Selection& entity);

// Appends a reflection probe (default 4 m half extents) at position, up to
// the 8 the renderer captures; returns its index or -1. Schedules a recapture.
int AddReflectionProbe(SE::SceneRuntime& scene, const DirectX::XMFLOAT3& position);

// Records an entity that was just appended at spawned.index; undo removes
// it again and redo restores the same instance.
void PushSpawnUndo(SE::SceneRuntime& scene, UndoStack& undo, SelectionSet& sel,
                   Selection spawned, const char* label);

// Removes every structural selected entity (one undo entry) and clears the
// selection. Returns true when anything was deleted.
bool DeleteSelection(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo);

// Appends a copy of every structural selected entity (one undo entry) and
// selects the copies, keeping the primary last. Returns true on success.
bool DuplicateSelection(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo);

// Editor visibility (the outliner eye; runtime only, not saved, not undoable).
// Entities without a visibility flag (camera, world, empties, actors,
// probes) report visible and ignore SetEntityVisible.
bool HasVisibilityToggle(const SE::SceneRuntime& scene, const Selection& entity);
bool IsEntityVisible(const SE::SceneRuntime& scene, const Selection& entity);
void SetEntityVisible(SE::SceneRuntime& scene, const Selection& entity, bool visible);
// UE H / Ctrl+H.
void HideSelection(SE::SceneRuntime& scene, const SelectionSet& sel);
void UnhideAll(SE::SceneRuntime& scene);

// Ctrl+A: every entity except World and Camera. SelectAllOfKind replaces the
// selection with every entity of the primary's kind.
void SelectAll(const SE::SceneRuntime& scene, SelectionSet& sel);
void SelectAllOfKind(const SE::SceneRuntime& scene, SelectionSet& sel, Selection::Kind kind);

} // namespace Editor
