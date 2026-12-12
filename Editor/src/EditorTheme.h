#pragma once

struct ImFont;

namespace Editor {

// UE5-like dark palette (blue accent) with Segoe UI and merged Material Icons.
// Call once after ImGui context creation, before the first frame.
void ApplyTheme();

// Standalone large Material Icons font for content-browser tiles
// (nullptr when the icon font is unavailable).
ImFont* LargeIconFont();

} // namespace Editor
