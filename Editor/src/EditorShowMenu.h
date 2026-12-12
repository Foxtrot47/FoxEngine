#pragma once

namespace SE { class SceneRuntime; }

namespace Editor {

struct ViewportOptions;

// UE "Show" menu entries by category (General, Lights, Effects, Actors,
// Physics) plus Game View / Realtime / Immersive. Call inside an open menu;
// shared by the viewport toolbar's Show menu and the main View menu.
void DrawShowFlagMenuItems(ViewportOptions& options, SE::SceneRuntime& scene);

} // namespace Editor
