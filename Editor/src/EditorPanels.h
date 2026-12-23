#pragma once
#include "Engine/RHI/D3D11Interop.h"
#include <d3d11.h>

namespace SE {
class SceneRuntime;
class AssetManager;
class ShaderLibrary;
}

namespace Editor {

// Begins a panel window; returns false (window already ended) when no scene
// is loaded.
bool BeginScenePanel(const char* name, SE::SceneRuntime& scene);

// Shared property editors used by the Details panel per selection kind.
void DrawSunProps(SE::SceneRuntime& scene);
void DrawSpotLightProps(SE::SceneRuntime& scene, int index);
void DrawPointLightProps(SE::SceneRuntime& scene, int index);
void DrawEmitterProps(SE::SceneRuntime& scene, int index, SE::AssetManager& assets,
                      SE::Rhi::Device& device, SE::ShaderLibrary& shaders);
void DrawReflectionProbeProps(SE::SceneRuntime& scene, int index);

} // namespace Editor
