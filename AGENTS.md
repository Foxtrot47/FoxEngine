# Repository Guidelines

FoxEngine is a C++17 Vulkan engine for Windows and Linux. A game is `project.json` + scenes + Lua scripts, run by the generic `FoxPlayer` and shipped with `FoxProject publish`. A game may add a C++ module (Game modules in `docs/Scripting.md`).

Read the document for the area you change, and update it when behaviour changes:

| Area | Document |
|---|---|
| Renderer, shaders, RHI, ray tracing, captures | `docs/Rendering.md` |
| Lua, bindings, input, `project.json`, publishing | `docs/Scripting.md` |
| Levels, meshes, materials, textures, colliders | `docs/Assets.md` |
| Cars, vehicle sound | `docs/Vehicles.md` |
| Sector4: AI tracks, racing lines, AI drivers, races | `Projects/Sector4/docs/Racing.md` |
| Sector4: importers of cars and tracks | `Projects/Sector4/docs/Importing.md` |
| Sector4: running it, menus | `Projects/Sector4/README.md` |
| HUDs and menus (`fox.ui`) | `docs/UI.md` |
| Editor and its MCP server | `Editor/README.md` |

## Build and Test

```powershell
# "x64 Native Tools" prompt of Visual Studio, LLVM on PATH, VCPKG_ROOT set
cmake --preset windows              # --fresh after a Visual Studio update or a generator change
cmake --build --preset windows      # --config RelWithDebInfo for profiling
ctest --preset windows              # -R <name> for one test
# build/bin/Debug/FoxPlayer.exe [--project <dir>] [--scene bistro.json]
# build/bin/Debug/FoxEditor.exe [--project <dir>]
# build/bin/Debug/FoxProject.exe [--project <dir>] help
```

```sh
# Linux: packages in .github/workflows/build.yml; mesa-vulkan-drivers has a CPU driver for machines without a GPU
cmake --preset linux && cmake --build --preset linux && ctest --preset linux
```

- `FoxCore` and `FoxEngine` are shared libraries that export every symbol: never compile with hidden visibility. `build/bin/<Config>/` holds only DLLs that games ship; `publish` copies them all.
- Clang on both systems; `cl.exe` is rejected. Windows still needs the Visual Studio headers, libraries and linker.
- New `.cpp` files in `Engine/src/` need a CMake configure. Those that need neither a window nor a GPU go in `CORE_SOURCES` in `Engine/CMakeLists.txt` (`src/Physics/` is included whole).
- Shaders, `.hlsli` files and Lua scripts reload while the player or editor runs (scripts only in Play mode), and so does a game's C++ module in the editor (Tools > Build and Reload C++). Other assets and engine C++ need a restart.
- `RenderParity` compares with local reference images and is skipped until they exist: see Captures in `docs/Rendering.md`.

| CMake option | Default | Effect |
|---|---|---|
| `FOX_DEFAULT_PROJECT` | `Projects/Showcase` | Project opened without `--project` |
| `FOX_GAMES` | `Projects/Sector4` | Directories of games with a C++ module to build; empty builds the engine alone |
| `FOX_NRD` | `ON` | Downloads NVIDIA's NRD denoiser. `OFF`: no ray-traced AO or reflections |
| `FOX_AUDIO`, `FOX_FMOD_ROOT` | `auto` | `fmod` when the SDK is found (Windows, tested with 2.04), else `null`, which is silent |
| `FOX_STEAMWORKS_ROOT` | empty | Steamworks SDK (tested with 1.65); builds Steam Input in |
| `FOX_FSR_SOURCE` | `OFF` on Windows | FSR 3.1 from source instead of AMD's signed libraries; always so on Linux |

**Never commit** the FMOD or Steamworks SDK, NRD's source or shader files, or anything extracted from another game: meshes, textures and sounds go to Google Drive with `Tools/content.py` (Content storage in `docs/Assets.md`). A game shipped with FMOD needs an FMOD licence and attribution; one with NRD must credit it and show NVIDIA's marks with their approval.

## Code Map

| Path | Contents |
|---|---|
| `Engine/` | Two shared libraries, all in `namespace SE` |
| – `FoxCore` | Project files, levels, physics (Jolt), vehicles, logging. No window or GPU; must not include `FoxEngine` headers |
| – `FoxEngine` | Renderer, window, input, audio, game UI, scripting, `SceneRuntime`. Links `FoxCore` |
| `Engine/include/Engine/RHI/Rhi.h` | Rendering interface; Vulkan 1.3 is its only backend |
| `Engine/Shaders/` | HLSL, compiled at run time by Slang |
| `Engine/Scripts/` | Lua prelude `fox/runtime.lua`, UI elements `fox/ui.lua`, generated API reference `types/fox.lua` |
| `Player/` | `FoxPlayer`: no game logic |
| `Editor/` | `FoxEditor`, the only user of Dear ImGui |
| `Tools/` | `FoxProject` (project CLI), `FoxCook` (meshes, textures), `content.py` (cars and tracks on Google Drive) |
| `Projects/Showcase/` | Engine samples and a shooting range; integration target |
| `Projects/Sector4/` | The racing game, with its own tools, docs and capture specs |
| `Tests/` | C++ tests, capture specs, `Fixtures/` kept apart from game content |

**Paths.** The project is chosen by `--project`, else the one beside the executable, else the nearest `project.json` above the cwd, else the default. It becomes the cwd, so `Assets/...` and `Cache/...` are project-relative. Engine files resolve through `SE::EnginePath("Engine/...")`.

## Coding Conventions

- **Naming**: types and public functions `PascalCase`, locals and private functions `camelCase`, members `m_`, constants `k_`.
- **Errors**: log with `SE_LOG_ERROR` and return false or null. No exceptions of our own.
- **No singletons**: `Engine` owns the subsystems and passes them by reference. The logger is the exception.
- **Comments**: only where the *why* is not obvious.
- **Headers**: public in `Engine/include/Engine/<Subsystem>/`, implementation in `Engine/src/<Subsystem>/`.
- **HLSL**: one file per shader, shared code in `.hlsli`; entry points `VS_Main`, `PS_Main`, `CS_Main`.
- **Lua**: `snake_case` functions, fields and properties; `PascalCase` classes, one per file, tests in `<Name>_test.lua` beside it.
- **Strings and paths**: every `std::string` is UTF-8. Asset paths use `/` and the exact case on disk.
- **Boundaries**: the engine never includes Player, Editor or Tools headers; they include only `<Engine/...>`. Lua and sol2 stay in `Engine/src/Scripting/`, `Engine/include/Engine/Scripting/` and the binding files of game modules, Jolt in `PhysicsWorld.cpp`.
- **Platform code**: in as few files as possible, behind `#ifdef _WIN32`. `FoxCore` includes `windows.h` only in `Logger.cpp` and `ProjectRoot.cpp`.

## Working Rules

1. **One milestone at a time.** Compile, run in a scene, commit, then start the next.
2. **The Showcase project is canonical** for engine features, Sector4 for racing. Wire features into them; gameplay belongs in Lua, not in `Player/`.
3. **No backwards compatibility.** Change formats and APIs cleanly: update every file in the repository, reject the old form, write no converters or shims.
4. **No premature abstraction.** Refactor when duplication hurts (three or more uses).
5. **Dependencies** come from vcpkg or `ThirdParty/`. Never paste library source.
6. **Commits** follow Conventional Commits, e.g. `feat(renderer): add GTAO pass`. In commits, docs and comments, never name the game that content came from: say "proprietary".
7. **Ray-traced effects are optional.** Each needs a raster fallback.
8. **Captures must repeat.** Pin any new per-frame variation (clock, async work, frame counter) in `SceneRuntime::SetDeterministic` or `RestartFrameSequence`.

Skeletal animation, entity parenting in the editor and multiple viewports do not exist yet.
