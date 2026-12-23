#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <memory>
#include "EditorSelection.h"

struct ID3D11Device;

namespace SE {
class SceneRuntime;
class ShaderLibrary;
}

namespace Editor {

class UndoStack;
struct EntityState;

// Turns Details-panel edits of the selected entity into undo entries. Begin
// snapshots the entity before its widgets draw; End watches ImGui's edit
// flag and, once the interaction finishes (drag released, combo closed,
// text committed), pushes one entry restoring the whole entity state.
// World settings are not tracked. Reflection probe edits recapture the
// probes once a gesture is committed and on its undo/redo, never per frame.
class PropertyUndoTracker
{
public:
    void Begin(SE::SceneRuntime& scene, const Selection& sel);
    void End(SE::SceneRuntime& scene, UndoStack& undo, SE::Rhi::Device& device,
             SE::ShaderLibrary& shaders);
    // Records an edit made outside an ImGui edit widget (buttons, popups);
    // call between Begin and End.
    void MarkEdited() { m_pending = m_before != nullptr; }

private:
    std::shared_ptr<const EntityState> m_before;
    bool m_pending       = false;
    bool m_editedBefore  = false;
};

} // namespace Editor
