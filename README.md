# FoxEngine

A Vulkan game engine for Windows and Linux, written in C++17. A game is a `project.json`, scenes and Lua scripts, run by one generic player and published as a standalone folder. A game that needs C++ adds a module, which the editor, the player and the tools load.

## Features

- **Rendering**: forward PBR with image-based lighting, reflection probes, decals, layered terrain, clearcoat and a procedural sky
- **Shadows**: four sun cascades, a shared atlas for point and spot lights, screen-space contact shadows
- **Ray tracing** (optional, each effect on its own): ambient occlusion, reflections and global illumination, plus a path-traced reference view
- **Image quality**: AMD FSR 4 / 3.1 upscaling and frame generation, TAA, FXAA, GTAO, physical auto-exposure, bloom, motion blur, volumetric fog
- **GPU particles**: simulated and drawn without CPU readback
- **Physics**: Jolt rigid bodies, triggers, raycasts and a character controller
- **Vehicles**: tire, aero, drivetrain and suspension simulation, with working mirrors, lights and engine sound
- **Game modules**: a game can add its own C++; Sector4's plans racing lines from each car's limits and drives AI cars that follow, pass, defend and make mistakes
- **Game UI**: HUDs and menus as declarative Lua trees with bindings, themes, transitions and gamepad navigation
- **Lua 5.4 scripting**: actors, coroutines, hot reload, headless unit tests, generated API reference
- **Editor**: Unreal-style level editor with Play mode, undo and an MCP server for coding agents

Ray tracing falls back to raster techniques on GPUs without it. FSR 4 and frame generation are Windows only.

## Requirements

- Windows 10+ x64 with the Visual Studio 2022 (or newer) C++ build tools, or Linux x64
- Clang, Ninja and CMake 3.30+. Linux needs Clang 19 or newer; Windows uses `clang-cl`, 22 or newer with Visual Studio 2026 (`cl.exe` is rejected)
- [vcpkg](https://github.com/microsoft/vcpkg), with `VCPKG_ROOT` set; it builds every library in `vcpkg.json`
- Git LFS, for images and meshes
- A GPU and driver with Vulkan 1.3

## Building

Windows, in an "x64 Native Tools" prompt with LLVM on `PATH`:

```powershell
cmake --preset windows
cmake --build --preset windows
ctest --preset windows
```

Linux, with the packages listed in `.github/workflows/build.yml`:

```sh
cmake --preset linux && cmake --build --preset linux && ctest --preset linux
```

Presets build Debug. Add `--config Release` to the build command for full speed. Linux builds go to `build-linux/`.

| Program | Purpose |
|---|---|
| `build/bin/Debug/FoxPlayer` | Runs the game (`--scene bistro.json` picks a scene) |
| `build/bin/Debug/FoxEditor` | Edits levels; F5 plays the open one ([manual](Editor/README.md)) |
| `build/bin/Debug/FoxProject` | Checks, tests, scaffolds and publishes a project |
| `build/bin/Debug/FoxCook` | Cooks meshes and compresses textures |

All of them open `Projects/Showcase`, the engine's samples and a shooting range, unless `--project <directory>` names another. [`Projects/Sector4`](Projects/Sector4/README.md) is a racing game. Shaders and Lua scripts reload while the game runs, and the editor rebuilds and reloads a game's C++ module; other assets need a restart.

Sector4's cars and tracks are not in the repository. With access to the project's Google Drive, `python Tools/content.py --project Projects/Sector4 pull` downloads them ([setup](docs/Assets.md#content-storage)).

## Making a game

Behaviour lives in **actors**: Lua classes made of components, with properties the editor shows for each placement.

```lua
local Brazier = fox.actor {
    components = {
        { name = "flames", type = "particle_emitter", preset = "Assets/Particles/Presets/fire_flipbook_default.json" },
        { name = "light", type = "point_light", color = vec3(2.6, 1.2, 0.45), position = vec3(0, 1.6, 0) },
    },
    properties = {
        { name = "brightness", type = "number", default = 1 },
    },
}

function Brazier:on_update(dt)
    self.light.intensity = self.brightness * (1 + 0.2 * math.sin(fox.time.time * 11))
end

return Brazier
```

```powershell
FoxProject new Lantern --dir Actors --actor   # actor class and its test
FoxProject check                              # validate project.json, scripts and scenes
FoxProject test                               # run the Lua unit tests
FoxProject publish                            # standalone game in out/Publish/<ProjectName>/
```

Publish from a Release build to distribute a game.

## Documentation

| Document | Covers |
|---|---|
| [Editor/README.md](Editor/README.md) | Using the editor, and its MCP server |
| [docs/Scripting.md](docs/Scripting.md) | Lua, `project.json`, `FoxProject`, publishing |
| [docs/Rendering.md](docs/Rendering.md) | Frame, ray tracing, exposure, shader slots, captures |
| [docs/Assets.md](docs/Assets.md) | Levels, meshes, materials, textures |
| [docs/Vehicles.md](docs/Vehicles.md) | Cars: definition, physics, sound |
| [docs/UI.md](docs/UI.md) | HUDs and menus |
| [Projects/Sector4/README.md](Projects/Sector4/README.md) | The racing game: its AI, tracks and importers |
| [AGENTS.md](AGENTS.md) | Rules and code map for contributors and coding agents |

## Licence

MIT, see [LICENSE](LICENSE).

The default build downloads NVIDIA's NRD denoiser, which has its own licence: a game that ships with it must credit NRD and show NVIDIA's marks, with their approval. Configure with `-DFOX_NRD=OFF` to build without it; ambient occlusion and reflections are then not ray-traced.
