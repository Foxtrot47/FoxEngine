# FoxEditor

The editor follows Unreal Editor conventions: navigation, selection modifiers,
transform tools, show flags, World Outliner and Details. It is not a complete
Unreal Editor clone. Engine coordinates remain **Y-up**; snap distances are
engine world units, not Unreal centimetres.

Launch with `FoxEditor.exe --project <directory-or-project.json>` to edit another
game; quote paths containing spaces. The default game is `Projects/Showcase`.
`--scene <file-or-path>` overrides its startup scene. Content, saves, logs and
`editor.ini` belong to the selected project; shaders, Lua runtime and fonts remain
engine-owned.

## Navigation

| Input | Perspective | Orthographic |
|---|---|---|
| RMB + drag | Look around | Pan |
| RMB + WASD / Q,E | Fly / global down, up | No fly movement |
| RMB + R,F | Local up, down | No fly movement |
| RMB + wheel | Adjust fly speed | Pan gesture; release RMB to wheel-zoom |
| LMB + drag | Move forward/back and turn | Marquee selection |
| LMB + RMB + drag | Pan | Zoom |
| MMB / Alt+MMB + drag | Pan | Pan |
| Alt+LMB + drag | Orbit focus pivot | Orbit without changing projection |
| Alt+RMB + drag | Dolly | Zoom extent |
| Wheel | Dolly | Zoom extent |
| F | Frame selection | Frame selection |

Arrow/numpad movement and Page Up/Down also work during perspective RMB fly.
Shift boosts fly speed. RMB+Z/C adjusts perspective FOV. Mouse navigation begins
only on the viewport image, not on toolbar controls, and ends on release or focus
loss. Clicking selects on release; camera drags do not change the selection.

View changes preserve camera position and orthographic zoom. The first switch to
orthographic initializes its extent from the current perspective focus distance.
**F** is the explicit framing command. Axis presets use exact directions; the
Isometric preset uses the classic equal-axis orthographic orientation. Orbiting
an axis preset changes its label to Orthographic, not Perspective.

## Shortcuts

Help > Keyboard Shortcuts lists every binding (with a filter). The main ones:

- `Q/W/E/R`: Select / Move / Rotate / Scale; `Space` cycles them
- Click: select; `Ctrl`+click: toggle; `Shift`+click: add; click on empty space clears
- Marquee: LMB drag in orthographic views, `Ctrl+Alt`+LMB drag in perspective;
  `Shift` adds, `Ctrl` (orthographic) removes
- `Alt` + gizmo drag: duplicate the selection and move the copies (one undo step)
- `Ctrl+A` select all, `Esc` deselect, `H` hide selected, `Ctrl+H` unhide all
- `End`: snap the selection down onto the first surface below it
- `F`: frame the selection; `Ctrl+B` / `Ctrl+Shift+B`: bring to / align with view
- `Ctrl+D`, `Del`, `F2`: duplicate, delete, rename
- `Ctrl+Z` / `Ctrl+Y` (or `Ctrl+Shift+Z`): undo / redo
- `Ctrl+N` / `Ctrl+S` / `Ctrl+Shift+S`: new scene / save / save as
- `Alt+G`, `Alt+J`/`H`/`K` (`Shift`: opposite side): perspective, top, front, left views
- `G` game view (hide editor helpers), `Ctrl+R` realtime preview, `F11` immersive viewport
- `F5`: Play / Stop; `Shift+F1`: release game focus while playing

Shortcuts do not fire while typing, in a popup or menu, during camera
navigation or during a gizmo or marquee drag.

## Layout

- **Menu bar**: File (New Scene, Open Scene, Open Recent, Save, Save As,
  Reload, Exit), Edit (undo/redo with labels, selection and transform
  commands, Project Settings, Editor Preferences), View (show flags, game
  view, realtime, immersive, statistics, axes), Window (toggle each panel,
  Reset Layout), Tools, Help.
- **Main toolbar**: save, open, undo, redo, transform tools, Play/Stop with
  the play session's script error count and game title, project settings,
  preferences.
- **Viewport toolbar**: view mode and camera settings, shading (Lit / Unlit /
  Wireframe), the Show menu; right-aligned transform tools, World/Local, the
  move/rotate/scale snap toggles with their steps and camera speed. A narrow
  viewport folds the right group into a Transform menu.
- **Outliner**: the level root with camera and sun, then folders (Lighting,
  Reflection, Geometry, Effects, Markers, Actors) with counts, eye toggles
  (per row and per folder), search, a category filter and a context menu
  acting on the whole selection. `Shift`+click selects a range, Up/Down move
  the selection, double-click frames.
- **Details**: a property grid for the primary selection: an editable name,
  categories (Transform first), row-level search and a reset arrow on every
  value that differs from its default. World Settings (physics, lighting
  debug views, material overrides, color grading, volumetric fog) use the
  same grid.
- **Project Settings** (Edit > Project Settings...): project-wide rendering
  settings saved in `project.json` under `graphics`, used by every scene:
  Rendering > Shadows, Post Processing (tone mapping and exposure, bloom,
  motion blur, ambient occlusion) and Anti-Aliasing (temporal AA / FSR
  upscaling, FXAA). Edits apply live (also while playing); Save writes
  `project.json`, Revert restores it, and the window marks unsaved changes.
- **Content Browser**: drag a tile into the viewport to place it where the
  cursor ray lands: meshes import asynchronously, particle presets become an
  emitter, scenes open (behind the unsaved-changes prompt).
- **Console** (tab next to Content Browser): every log message with
  Info/Warning/Error and text filters; its Lua line evaluates code in the
  play session.
- **Status bar**: scene file and unsaved marker, play state, the
  newest log line, load progress, CPU/RAM/GPU/VRAM usage and fps.

Editor Preferences (camera speed and sensitivity, snap steps, UI scale), the
gizmo and snap settings, show flags, view options, open panels and recent
scenes persist in `editor.ini` with the dock layout.

## Viewport visualization

Editor helpers are drawn after post-processing, depth-tested against the
scene (hidden parts faded), so TAA, bloom and tone mapping never touch them.
The Show menu toggles each group:

- Ground grid (adaptive 1/10/100 m, red X and blue Z axes) in perspective;
  axis-aligned orthographic views keep the drafting grid
- Billboard icons for the sun, lights, emitters, probes, empties, decals and
  mesh-less actors (clickable)
- Orange selection outline for meshes and actor meshes
- Point light radius, spot light inner/outer cones, sun direction
- Reflection probe influence and blend boxes
- Emitter spawn volume and velocity range
- Actor box/sphere/light/emitter components, empty tripods
- Collision (mesh and actor colliders), physics floor, character spawn
- World bounds, pivot

Reflection probes (`settings.reflectionProbes`) are editor entities: add
them from the Outliner, move them, scale their half extents, edit their blend
distance; they recapture when an edit ends. Spot lights take the rotate gizmo
(pitch and yaw of their direction).

## Play mode

`F5` or the Play button in the main toolbar plays the current
*unsaved* edit state: the scene is serialized and reloaded as a fresh copy, and
`project.json` (autoloads, input actions) starts a Lua session with hot reload.
Clicking the viewport image gives the game input focus; clicking another editor
window, `Shift+F1` or leaving the app releases it (and the captured cursor).
While playing, editing, gizmos, picking and Open/Save/Reload are disabled; the
Outliner and Details show live values read-only. Project Settings edits still
apply to the running game and stay after Stop (unsaved until you save them).
The red badge next to Stop
counts the session's script errors (details in the Console); `fox.app.quit()`
stops play. Stop reloads the edit state and restores the editor camera; the undo
history is cleared because it pointed into the replaced scene. Closing the
window while playing stops first and offers to save the edit state.

## Scripts and empties

Details shows a Scripts section for every entity kind except the spot light and
World: per script a header (open in the default program, remove), widgets for
the properties the script declares (`fox.script{ properties = ... }`) and a
reset button for overridden values. Only overrides are stored; setting a value
back to its default removes the override. Entity properties pick from entities
that have a level id (saved entities), scene properties from the project scene
list. "Add Script" lists the loadable `Assets/Scripts/**/*.lua` files (tests
excluded). Schemas come from a separate headless Lua session and refresh when
files change.

Empty entities (`+ Add > Empty Entity`) carry only a transform and scripts; they
support rename, duplicate, delete, gizmos and undo, and are picked through
their viewport icon.

Decals (`+ Add > Decal`, listed under Effects) project their albedo and
normal textures onto the surfaces inside their box, along local -Y; the
transform scale is the box size in metres. A selected decal shows its box and
projection arrow. They are picked through their icon or their box, support
the eye toggle, rename, duplicate, delete, gizmos (move, rotate, scale) and
undo, and Details edits their textures, tint, opacity, roughness, metallic,
normal strength, angle fade, sort order and the albedo/material toggles.

## Undo and scene files

Undo covers gizmo transforms (multi-selection drags and Alt+drag duplicates
are one entry each), snap to floor, Details edits (script components included)
of every entity kind except the World settings, outliner add/duplicate/delete/
rename, and Content Browser placements. Deleted entities are kept alive on
the stack (including particle GPU buffers) and reinserted at their original
index, so earlier entries stay valid; the stack only resets when a scene loads.
Visibility (eye, `H`, `Ctrl+H`) is editor-only: not recorded and not saved. The
Edit menu shows the next undo/redo label.

File > Open Scene lists `Assets/Scenes`. Save As writes `<name>.json` there and
switches the editor to it. Opening or reloading a scene (menu or Content
Browser) and closing the window prompt Save / Don't Save / Cancel when the
serialized scene differs from the last save.

## MCP server

The editor serves the Model Context Protocol (Streamable HTTP, JSON responses,
no sessions or SSE) at `http://127.0.0.1:47800/mcp` so a coding agent can inspect
and drive it; the repository's `.mcp.json` points clients there.
`--mcp-port <port>` picks another port, `--no-mcp` disables it, and a port that
is in use only logs a warning. It binds loopback only and refuses requests whose
`Host` or `Origin` is not localhost/127.0.0.1 (DNS rebinding).

Requests are parsed on connection threads; every tool runs on the main thread at
the start of the frame, so calls see the same state as the UI. Tools:

| Group | Tools |
|---|---|
| Inspect | `editor_status`, `list_entities`, `get_entity`, `get_scene_json`, `get_logs`, `screenshot` (`viewport`, `viewport_ui`, `window`) |
| Edit (undoable) | `select`, `set_transform`, `rename_entity`, `add_entity`, `duplicate_entity`, `delete_entity`, `undo`, `redo` |
| Scene files | `save_scene`, `open_scene` (refuses unsaved changes unless `discard_changes`), `apply_scene_json` (loads edited FoxLevel JSON as the unsaved edit state) |
| View | `set_camera`, `frame_entity`, `set_view_options` |
| Play | `play` (`start`/`stop`), `eval_lua`, `play_input`, `wait_frames` |

Entities are addressed as `{kind, index}`, `{id}` or `{name}`; kinds include
`reflection_probe` (no id; named `Reflection Probe N`) and `decal` (described
with `visible` and its decal fields `albedo`, `normal`, `color`, `opacity`,
`roughness`, `metallic`, `normalStrength`, `angleFadeStart`, `angleFadeEnd`,
`sortOrder`, `affectAlbedo`, `affectMaterial`; `add_entity` type `decal`; edit
those fields through `apply_scene_json`). `select` takes one
`target`, several `targets` with `mode` (`set`, `add`, `toggle`, `remove`) or
`clear`; `editor_status` reports the primary `selection`, every `selected` ref
and `selected_count`. `set_transform` takes rotation for meshes, empties,
decals, actors and spot lights (pitch, yaw) and scale for meshes, empties,
decals, actors and probes (half extents). `set_view_options` sets each show flag as
`show_<flag>` (`show_grid`, `show_icons`, `show_selection_outline`,
`show_light_radius`, `show_light_cones`, `show_reflection_probes`,
`show_particle_shapes`, `show_actor_components`, `show_empties`,
`show_character_spawn`, `show_physics_floor`, `show_bounds`, `show_pivot`)
besides `show_colliders`, `show_track` (the AI track corridor and planned racing lines, also drawn in play), `show_axes`, `show_stats`, `game_view`, `realtime`,
`immersive`, `shading` and `gizmo`. Edits are refused
while playing or loading. `play_input` holds keys (`fox.Key` names) or project
input actions, adds mouse deltas, points at `mouse_position` (viewport pixels) and types `text`
for N frames, which also works the game's own UI (`fox.ui.dump()` through `eval_lua` lists its elements); while it runs the game has
input focus and cursor capture is virtual (the OS cursor is never hidden or
clipped). Screenshots work while the window is minimized or covered: ImGui keeps
the swap-chain size as its display size when the client area is 0x0.

`editor_status.stats` reports the last frame: `fps`, `frame_ms`, `draw_calls`
(main forward pass; an instanced draw counts once), `shadow_draw_calls` (sun
cascades, point faces and spot pass), `planar_draw_calls`, `culled` (mesh and
submesh frustum rejects), `occluded` (submeshes in view but hidden behind
others, not drawn), `instanced_draws`/`instanced_items` (forward-pass
instanced draws and the submeshes they cover), `gpu_ms` (object of smoothed GPU
milliseconds per scope: `shadows`, `planar`, `probes`, `forward`, `ao`, `fog`,
`temporal`, `motion_blur`, `bloom`, `tonemap`, plus `frame` for Render through
PostProcess; timestamps read a few frames late), `exposure` (auto-exposure
`metered_ev100`, `adapted_ev100`, `compensation_ev` and the applied `exposure`
multiplier, read a few frames late; null while auto-exposure is off) and the asset
cache counts. `editor_status.scripts.ui` has the cost of the game UI while playing
(`update_ms`, `paint_ms`, `elements`, `primitives`, `draw_calls`). The viewport statistics panel shows the same figures, per-scope
GPU times included.

## Rendering limits

Orthographic views skip perspective-only AO, volumetric fog and FSR rather than
reconstructing incorrect rays/depth. Returning to perspective restores their
existing enabled settings. Shadow cascades fit parallel orthographic slices.
Unlit and Wireframe omit lighting post-effects; tone mapping/grading still apply.
Realtime-off holds simulation time (including fog drift) but continues rendering
so camera navigation and editing remain responsive.

During tiny viewport/layout transitions, FSR waits for at least 2x2 render pixels
before creating its half-resolution resources; the selected AA mode is preserved.

Hierarchy (parenting in the outliner), multiple viewports and customizable
key bindings are not supported.

## Validation

`EditorCameraTests` covers projection changes without repositioning/zoom resets,
exact axis bases, viewport-scaled panning, portrait/landscape focus framing,
parallel ortho pick rays, dolly clamping and orthographic shadow-volume coverage.
`EditorMcpTests` covers HTTP request parsing, Host/Origin checks, MCP version
negotiation, JSON-RPC errors and a loopback socket round trip. `EditorUndoTests`
covers multi-selection delete/duplicate undo with index shifting, reflection
probe edits, spot light rotation round trips, snap to floor, bring to view and
hide/unhide.

Manual interaction checklist:

1. Switch every view, zoom, switch again: position/ortho extent must not reset.
2. In ortho, RMB/MMB pan; LMB+RMB zoom; Alt+LMB remains orthographic.
3. In perspective, fly, then add/remove LMB: chord changes must not jump.
4. Move the pointer into the viewport and click: no camera movement on press.
5. Manipulate each gizmo with World/Local and snap toggles on a multi-selection,
   Alt+drag a copy; undo the changes.
6. Click toolbar controls, type in search, and use popups: no camera/picking leaks.
7. Toggle Lit/Unlit/Wireframe, every Show flag, G, Ctrl+R and F11; restore each mode.
8. Marquee-select in Top and with Ctrl+Alt in perspective; drag a mesh and a
   particle preset from the Content Browser into the viewport.
9. Resize to a narrow viewport and check the collapsed transform menu.
10. Add, duplicate and delete each entity kind, edit Details sliders/combos, then
   undo everything and redo it: indices, names and selection must round-trip
   and the title's `*` must clear when fully undone.
11. Edit, then Open/Reload/close the window: Cancel keeps the scene, Don't Save
    discards, Save writes first. Save As creates a new file and retitles.
