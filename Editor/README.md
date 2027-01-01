# FoxEditor

The level editor. Navigation, selection, transform tools and panels follow
Unreal Editor, but the world is **Y-up** and measured in metres.

`FoxEditor` opens `Projects/Showcase`; `--project <directory>` opens another game
and `--scene <file>` another level.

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

While flying, arrows and Page Up/Down also move, Shift is faster and Z/C change
the field of view. Switching views keeps the camera's position and zoom.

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
- `Ctrl+Alt+F11`: build and reload the game's C++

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
  Rendering > Shadows, Ambient Occlusion, Reflections, Global Illumination
  (each with its own Ray Traced switch), Ray Tracing (the master switch), Post
  Processing (tone mapping and exposure, bloom, motion blur) and Anti-Aliasing
  (temporal AA / FSR upscaling, FXAA). Edits apply live (also while playing);
  Save writes `project.json`, Revert restores it, and the window marks unsaved
  changes.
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

- Click the viewport to give the game input; `Shift+F1`, another panel or leaving
  the app takes it back.
- Editing is disabled; the Outliner and Details show live values. Project
  Settings still apply, and stay after Stop.
- The red badge next to Stop counts script errors; the Console has the details.
- Stop restores the edit state and camera, and clears the undo history.

## Actors, empties and decals

Only actors have behaviour (`+ Add > Actors`). Details shows the properties
their class declares, overrides of its components, and a Scripts section to add
more scripts. Only what differs from the class is saved; the reset arrow removes
an override.

Empty entities (`+ Add > Empty Entity`) are markers with only a transform.

Decals (`+ Add > Decal`) project their textures onto the surfaces inside their
box, along local -Y; the scale is the box size in metres.

## Undo and scene files

Undo covers every entity edit, but not World Settings or Project Settings. It
resets when a scene loads. Visibility (eye, `H`, `Ctrl+H`) is editor-only:
neither recorded nor saved.

Scenes live in `Assets/Scenes`. Opening another one or closing the window asks
to save when something changed.

## MCP server

A coding agent can inspect and drive the editor through the Model Context
Protocol at `http://127.0.0.1:47800/mcp`; the repository's `.mcp.json` points
clients there. It accepts local connections only. `--mcp-port <port>` picks
another port, `--no-mcp` turns it off.

| Group | Tools |
|---|---|
| Inspect | `editor_status`, `list_entities`, `get_entity`, `get_scene_json`, `get_logs`, `screenshot` (`viewport`, `viewport_ui`, `window`) |
| Edit (undoable) | `select`, `set_transform`, `rename_entity`, `add_entity`, `duplicate_entity`, `delete_entity`, `undo`, `redo` |
| Scene files | `save_scene`, `open_scene` (refuses unsaved changes unless `discard_changes`), `apply_scene_json` (loads edited FoxLevel JSON as the unsaved edit state) |
| View | `set_camera`, `frame_entity`, `set_view_options` |
| Play | `play` (`start`/`stop`), `eval_lua`, `play_input`, `wait_frames` |

Each tool describes its own parameters. Worth knowing:

- Address an entity as `{kind, index}`, `{id}` or `{name}`.
- Edits are refused while playing or loading.
- What no tool edits, such as a decal's textures, goes through
  `apply_scene_json`.
- Screenshots work while the window is minimized or covered.
- `set_view_options` also takes the debug views of the project's C++ module,
  listed under Show > Game.
- To click the game's UI, find elements with `eval_lua` and `fox.ui.dump()`,
  then `play_input` with `mouse_position` and `["MouseLeft"]`; `text` types.
- `play_input` takes key names or input actions, and never touches the real
  cursor.
- `editor_status` includes frame statistics: draw calls, GPU memory, GPU time per pass and
  exposure. The viewport's statistics panel shows the same.

## Game modules

A project whose `project.json` names a `module` has C++ of its own (Game modules
in [docs/Scripting.md](../docs/Scripting.md)). The editor loads a new build of it
without a restart, whether from a terminal or from Tools > Build and Reload C++,
which stops Play, builds the editor's configuration and writes the compiler's
output to the Console.

- The open scene loads again with its unsaved edits, and the camera stays. Undo
  history, selection and the module's Show > Game views are reset.
- During Play, a new build waits until Play stops. A failed build changes nothing.
- Restart the editor after a change to the engine. On Windows, close it first: the
  linker cannot replace libraries in use.
- MCP accepts a new module's view options at once, but lists them in `tools/list`
  only after a restart.

## Limits

- Orthographic views have no ambient occlusion, ray-traced reflections, fog or
  FSR. Unlit and Wireframe have no lighting effects.
- With realtime off, simulation stops but the view still renders.
- No entity parenting, multiple viewports or custom key bindings.

## Manual test

`EditorCameraTests`, `EditorMcpTests` and `EditorUndoTests` cover the logic.
After a change to interaction, also check:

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
