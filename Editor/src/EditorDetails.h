#pragma once
#include <cstdint>
#include <d3d11.h>
#include "EditorSelection.h"
#include "EditorUndo.h"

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
// the gesture ends. outWidth and outHeight are the viewport dimensions (used
// by world FSR settings). While playing everything is shown read-only.
void DrawDetailsPanel(SE::SceneRuntime& scene, SelectionSet& sel, UndoStack& undo,
                      SE::AssetManager& assets, ID3D11Device* device,
                      SE::ShaderLibrary& shaders, uint32_t outWidth, uint32_t outHeight,
                      ScriptCatalog& scripts, bool playing);

} // namespace Editor
