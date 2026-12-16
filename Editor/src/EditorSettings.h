#pragma once

namespace SE {
class SceneRuntime;
}

namespace Editor {

// World Settings shown in Details when the level root is selected: world
// physics (gravity, floor, character spawn), lighting debug views, global
// material overrides, color grading and volumetric fog, as property-grid
// categories. Call inside an active PropertyGrid. The project-wide rendering
// settings live in Edit > Project Settings (EditorProjectSettings.h).
void DrawWorldProps(SE::SceneRuntime& scene);

} // namespace Editor
