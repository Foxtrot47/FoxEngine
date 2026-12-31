#pragma once
#include <cstdint>
#include <imgui.h>

namespace SE {
class SceneRuntime;
class AssetManager;
struct ScriptUiStats;
}

namespace Editor {

// UE "stat unit"-style translucent panel in the top-right corner of the
// viewport image: frame and GPU times (total and per render scope), draw
// call counts, cache sizes and the adapted exposure. gameUi (play mode only,
// else null) adds the cost of the game's own UI.
void DrawStatsOverlay(const SE::SceneRuntime& scene, const SE::AssetManager& assets,
                      const SE::ScriptUiStats* gameUi, float frameMs, uint32_t width, uint32_t height,
                      ImVec2 imageMin, ImVec2 imageMax);

// "Realtime Off" badge in the viewport corner (UE shows it while the
// viewport does not animate).
void DrawRealtimeOffBadge(ImVec2 imageMin, ImVec2 imageMax);

} // namespace Editor
