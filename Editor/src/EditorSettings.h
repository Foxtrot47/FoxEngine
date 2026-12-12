#pragma once
#include <cstdint>

namespace SE {
class SceneRuntime;
}

namespace Editor {

// World Settings shown in Details when the level root is selected: global
// material overrides, lighting debug views, world physics (gravity, floor,
// character spawn), and the post-process chain, as property-grid
// categories. Call inside an active PropertyGrid. outWidth/outHeight are the
// viewport dimensions used by the FSR upscaling readout.
void DrawWorldProps(SE::SceneRuntime& scene, uint32_t outWidth, uint32_t outHeight);

} // namespace Editor
