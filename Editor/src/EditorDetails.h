#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>
#include "EditorSelection.h"
#include "EditorUndo.h"
#include "EditorPropertyUndo.h"

namespace SE {
class SceneRuntime;
class AssetManager;
class ShaderLibrary;
}

namespace Editor {

class ScriptCatalog;

// Property inspector (UE Details) for the primary selection, including the
// entity's script components; with several entities selected a header
// names the count and edits target the primary. Edits push undo entries once
// the gesture ends. While playing everything is shown read-only.
void DrawDetailsPanel(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
                      PropertyUndoTracker& propertyUndo,
                      SE::AssetManager& assets, SE::Rhi::Device& device,
                      SE::ShaderLibrary& shaders, ScriptCatalog& scripts, bool playing);

} // namespace Editor
