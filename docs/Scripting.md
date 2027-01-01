# Scripting and projects

Gameplay is Lua 5.4. `Engine/Scripts/types/fox.lua` documents every function; open the repository with the Lua language server for completion. For a project elsewhere, add `<engine>/Engine/Scripts/types` to `workspace.library`.

## Actors

A script is a module under `Assets/Scripts/` that returns a class; `require("Game.CameraMath")` loads `Assets/Scripts/Game/CameraMath.lua`. Only actors have behaviour: meshes, lights and empties in a level take no scripts.

`fox.actor { base, components, properties }` declares a class. Each component becomes `self.<name>`:

| Component | Notes |
|---|---|
| `mesh`, `point_light`, `particle_emitter` | |
| `box`, `sphere` | Shape and collider. `visible = false` keeps only the collider, `collision = false` only the shape; `color`, `emissive` and `cast_shadows` style it |

A placement stores only what differs from the class:

```json
{ "id": "0000000000000005", "name": "Brazier Right",
  "actor": "Assets/Scripts/Actors/Brazier.lua",
  "components": { "transform": { "position": [3.5, 0, 2] }, "light": { "color": [0.6, 1.4, 2.8] } },
  "properties": { "brightness": 1.5 },
  "scripts": [ { "script": "Assets/Scripts/Examples/Bobber.lua", "properties": { "amplitude": 0.6 } } ] }
```

- `scripts` adds `fox.script { properties = ... }` components, which run after the class.
- `fox.world.spawn(class, { position, properties, components })` creates actors at run time; `fox.world.actors` and `fox.world.destroy` complete the set.
- **Autoloads** (`project.json`) belong to no level, live for the whole session and receive `on_scene_loaded(scene)`.
- An actor class with `controls_camera = true` owns the camera.
- Name assets as literal `"Assets/..."` strings: publish finds them by scanning the scripts.

Examples: `Scenes/actors.json`, and `Scenes/shooting_range.json` for first-person gameplay.

## Lifecycle

Each frame: coroutines → `on_update(dt)` → physics steps with `on_fixed_update(dt)` → `on_hit(hit)` → `on_late_update(dt)` → UI events and bindings. Also `on_enable`, `on_start`, `on_disable`, `on_destroy` and `on_reload`. All are optional. `on_ui` returns the script's interface once: see [UI.md](UI.md).

- `on_hit` runs once per pair until the bodies separate, and only when one is dynamic. Resting bodies report again when they wake, so filter on `hit.speed`. `fox.character` never reports.
- `self:start_coroutine(fn)` with `fox.wait(seconds)` or `fox.wait_frames(n)` spreads work over frames.
- `fox.time.scale = 0` pauses physics and particles; `on_update` (with `dt` 0) and the UI keep running.
- `fox.storage.get` and `set` keep the player's data between runs, per project; headless sessions and captures keep it in memory.
- Keep state on `self`: locals of a module reset on hot reload.

**Errors and safety.** A failing instance logs its traceback and stops until its file is saved again. A callback is aborted after 5 seconds. Unknown `fox.*` fields are errors. `io`, `load` and most of `os` and `debug` are not available.

## Input

Actions are declared in `project.json`; names come from `fox.Key` and `fox.InputAxis`:

```json
"input": {
  "jump": ["Space", "Gamepad.A"],
  "steer": { "positive": ["D", "Gamepad.LeftX"], "negative": ["A"] },
  "look": { "x": ["Gamepad.RightX"], "y": ["Gamepad.RightY"] }
},
"inputSets": { "driving": ["steer"] }
```

Read them with `action_pressed("jump")`, `action_value("steer")` and `action_vector("look")`. Actions in a set work only while it is active (`fox.input.set_action_set("driving")`).

**Steam Input** (player only, needs `steam.appId`) feeds the same actions. Its manifest and default Xbox layout are generated from `input`. A stick can feed one action per set, so actions that share a stick belong in different sets, and a script must activate one.

## project.json

Comments are allowed. Unknown keys, bad key names and missing files are errors.

| Key | Contents |
|---|---|
| `name`, `startupScene` | |
| `scenes` | Published scenes; empty means every scene |
| `autoload` | Script paths, or `{ "script", "properties" }` |
| `input`, `inputSets`, `steam` | See Input |
| `module` | The game's C++ library, see Game modules |
| `window` | `title`, `width`, `height`, `fullscreen` |
| `graphics` | Rendering settings, used by every level: see [Rendering.md](Rendering.md) |

The editor edits `graphics` in Edit > Project Settings. Every scene load applies it again, undoing what scripts changed through `fox.graphics`.

## Game modules

Most games need no C++. One that does, such as `Projects/Sector4`, builds a shared library and names it in `project.json`: `"module": "MyGame"`. `FoxEditor`, `FoxPlayer` and `FoxProject` load `Modules/MyGame.dll` (`.so` on Linux) from their own directory. Actors stay Lua classes; a module adds scene systems and Lua functions for them.

```cmake
# <game>/CMakeLists.txt; the directory is listed in the CMake option FOX_GAMES
fox_add_game_module(MyGame SOURCES Source/Module.cpp LIBRARIES MyGameCode)
```

```cpp
class Module : public SE::GameModule { /* ... */ };
FOX_GAME_MODULE(MyGame::Module)
```

`GameModule` (`Engine/Game/GameModule.h`) is the library's one object:

| Function | Purpose |
|---|---|
| `CreateSceneExtension` | The module's part of each scene runtime |
| `BindScripts` | Lua functions and classes under the module's own table, its name in lower case (`mygame.*`), with `ScriptApi` as in Adding a binding |
| `PrepareLevel` | Reads what a level's `settings.game` names, on the load worker. Setting `error` fails the load |
| `CheckLevel`, `LevelFiles`, `VehicleFiles`, `CacheDirectories` | What `FoxProject check` validates and `publish` ships |

`settings.game` of a level and `game` of a `vehicle.json` are objects that only the module reads.

`SceneExtension` (`Engine/Scene/SceneExtension.h`) follows the scene. In the order of a frame:

1. `OnUpdate`, before actors and physics
2. `OnVehicleSpawned`, once a requested car's meshes are loaded
3. `OnPostPhysics(dt)`, after the cars' smoke and tyre marks
4. `OnBeforeRender`, outside render passes, when each car's cockpit is up to date
5. `OnDrawBlended`, in every lit view after the opaque surfaces
6. `OnDrawOverlay`, last in the main view

`OnLevelLoaded`, `OnVehicleRequested`, `OnVehicleReset` and `OnVehicleRemoved` come when that happens. `ViewToggles` lists debug views for the editor.

A module's shaders belong in `Assets/Shaders`. Give the device their absolute path, or they are looked up among the engine's; they can include the `.hlsli` files of `Engine/Shaders`.

Lua and sol2 may be included only by a module's binding files. The libraries export every symbol, so no declaration needs a macro.

## FoxProject

`FoxProject [--project <dir>] <command>`. Exit codes: 0 success, 1 failure, 2 usage error.

| Command | Purpose |
|---|---|
| `new <Name> [--dir <dir>] [--actor]` | Script or actor class, with its test |
| `check` | Validate `project.json`, every script and every scene |
| `test [filter]` | Run `*_test.lua` headless (`fox.test.case`, `expect`, `expect_eq`, `expect_near`) |
| `eval <lua>` | Run Lua in a headless session |
| `compare <reference> <captured> [--exact]` | Compare two capture folders |
| `api [--check]` | Regenerate or verify `types/fox.lua` and, with a module, the project's `Types/<module>.lua` |
| `audio-render <vehicle.json> --trace <csv> --out <wav>` | Render a car's sound along recorded driving data |
| `publish [--out <dir>] [--clean] [--archive]` | Check, then write the standalone game; `--archive` packs it |

**Publishing** writes `out/Publish/<ProjectName>/`: the player under the project's name, engine resources, scripts without tests, and the published scenes with their assets. A module goes to `Modules/`, with everything in `Assets/Shaders` and the files and caches it names.

- Publish from a Release build, on the system the game is for.
- Every published scene must load: a mesh with neither a source nor a cooked file aborts it.
- Players need the Microsoft Visual C++ x64 redistributable, or on Linux a glibc as new as the build machine's.

## Adding a binding

1. Add it to `Engine/src/Scripting/Bindings/Bind<Area>.cpp` with `api.Module(...)` or `api.Class<T>(...)`. The signature and doc strings become the reference. Raise Lua errors with `Raise(fmt, ...)`.
2. Run `FoxProject api` and commit `types/fox.lua`; never edit it by hand. A test fails when it is stale.

The Lua side of the API (`fox.actor`, `fox.wait`, `fox.test`, ...) is in `Engine/Scripts/fox/runtime.lua`. Actor classes are resolved on the main thread before a level's load worker starts.
