# FoxEngine

A from-scratch Vulkan rendering engine for Windows and Linux, written in C++17. Features a physically-based forward renderer, real-time shadows, GPU particle system, post-processing pipeline, custom physics, Lua scripting, a level editor, and ImGui debug tooling. Games are scenes plus Lua scripts, run by a generic player executable and published as a standalone folder.

## Features

### Rendering
- **PBR Forward Pipeline** — Cook-Torrance BRDF (GGX + Smith-Schlick + Fresnel)
- **Image-Based Lighting** — GPU-generated diffuse irradiance, GGX-prefiltered specular reflections, and BRDF LUT
- **Stable Reflections** — Environment fallback everywhere plus an optional roughness-aware planar reflector
- **Shadows** — Cascaded shadow maps (4-cascade), point light cube shadows, spot light shadow maps
- **Post-Processing** — HDR rendering, ACES/Reinhard tone mapping, volumetric fog / god rays, FXAA, TAA
- **Upscaling** — AMD FSR (FSR 4 on GPUs that support it, else 3.1)
- **Screen-Space Effects** — GTAO (ground-truth ambient occlusion: horizon search, analytic arc integral, temporal accumulation, depth-aware denoise)
- **Bloom** — Dual Kawase blur chain with threshold
- **Emissive Materials** — Per-texture emissive with intensity/color
- **Alpha Support** — Alpha test for foliage, alpha blending for transparent materials
- **Render Queue** — Front-to-back opaque, back-to-front transparent, frustum culling

### GPU Particle System
- **Fully GPU-driven** — Compute shaders for emit/update, indirect draw (no CPU readback)
- **Flipbook atlas** — Animated sprite sheets (configurable grid + frame count)
- **Shader modes** — Textured billboard (flipbook) or procedural ember glow
- **Per-emitter blend** — Additive (fire/embers) or alpha blend (smoke)
- **Soft particles** — Depth-fade near geometry intersections
- **HDR particles** — Colors above 1.0 trigger bloom glow
- **Emission mode** — Continuous or single/manual burst trigger
- **Billboard orientation** — Fixed angle with optional random rotation
- **Texture rotation** — Per-emitter UV rotation to correct source texture orientation
- **Tracer support** — Velocity-aligned billboard stretch for bullet tracers
- **Volume emitters** — Sphere or box spawn regions for localized effects and atmospheric dust
- **Lit particles** — Optional directional/environment response for smoke and dust
- **Preset defaults** — Load emitter default presets from JSON in `Assets/Particles/Presets/`

### Engine Systems
- **Scene Management** — Asynchronous dependency preparation for JSON scenes, with objects + particles + lights
- **Physics** — AABB/Sphere/OBB narrowphase, rigidbody dynamics, collision response, raycasting, character controller
- **Input** — keyboard, mouse and gamepads through SDL3, optionally Steam Input
- **Asset Pipeline** — Concurrent CPU preparation, main-thread GPU uploads, in-memory caching, DDS/PNG/JPEG/TGA texture loading, and Assimp mesh import
- **Lighting** — Directional + point + spot lights, all with shadow support
- **Scripting**: Lua 5.4 script components and autoloads with lifecycle callbacks, coroutines, hot reload, editor Play mode, headless unit tests, and a generated LuaLS API reference

## Requirements

- Windows 10+ (x64) with the Visual Studio 2022 or newer C++ build tools, or Linux (x64)
- Clang (`clang-cl` on Windows) and Ninja
- A GPU and driver with Vulkan 1.3
- CMake 3.25+
- [vcpkg](https://github.com/microsoft/vcpkg) (refer microsoft docs on how to setup)

## Building

In an "x64 Native Tools" prompt of Visual Studio, with LLVM on `PATH` and `VCPKG_ROOT` set:

```powershell
cmake --preset windows    # --fresh once if build/ was made by Visual Studio
cmake --build --preset windows
```

On Linux, with the system packages listed in `.github/workflows/build.yml`:

```sh
export VCPKG_ROOT=path/to/vcpkg
cmake --preset linux && cmake --build --preset linux && ctest --preset linux
```

The build produces:

- `build/Player/Debug/FoxPlayer.exe`: runs `Projects/Showcase/project.json` by default (`--scene bistro.json` overrides the startup scene)
- `build/Editor/Debug/FoxEditor.exe`: level editor; F5 plays the open level
- `build/Tools/FoxProject/Debug/FoxProject.exe`: project command line (scripts, tests, validation, publishing)

Select another game with `--project <directory-or-project.json>` in FoxPlayer, FoxEditor, FoxProject, or FoxCook. Paths containing spaces must be quoted. Without it, selection prefers a project beside the executable, then the nearest `project.json` above the current directory, then the sample project (`Projects/Showcase`, configurable with CMake `-DFOX_DEFAULT_PROJECT=<path>`). An invalid explicit project is an error, not a fallback.

The selected project owns `Assets/`, `Cache/`, logs, and editor layout files. Asset paths inside scenes/scripts remain `Assets/...`; the process working directory is the project root. Shaders, the Lua runtime, API stubs, and editor fonts resolve from the engine root independently. Published games carry their own `Engine/` resources beside the executable and need no source checkout.

**Shader/asset iteration**: Edit any `.hlsl` or asset file and re-run the exe; no rebuild needed. Lua scripts hot reload while the game runs. Only C++ changes require a build.

## Scripting

Gameplay is written in Lua 5.4. Behaviour lives on **actors**: a class declares the components it is built from and the properties the editor exposes per placement:

```lua
local Brazier = fox.actor {
    components = {
        { name = "flames", type = "particle_emitter", preset = "Assets/Particles/Presets/fire_flipbook_default.json" },
        { name = "light", type = "point_light", color = vec3(2.6, 1.2, 0.45), position = vec3(0, 1.6, 0) },
    },
    properties = {
        { name = "brightness", type = "number", default = 1, tooltip = "Light intensity before flicker." },
    },
}

function Brazier:on_update(dt)
    self.light.intensity = self.brightness * (1 + 0.2 * math.sin(fox.time.time * 11))
end

return Brazier
```

Place actors from the editor (Outliner → Add → Actors) and edit their properties, per-component overrides and extra `fox.script` components in Details, or create them at runtime with `fox.world.spawn`. Global scripts go under `autoload` in `project.json`, which also names the startup scene, the published scenes, input actions and window settings. Press F5 in the editor to play the level; saving a script while the game runs hot-reloads it.

`FoxProject` covers the rest of the workflow:

```powershell
FoxProject new Lantern --dir Actors --actor  # placeable fox.actor class + Lantern_test.lua
FoxProject new Door --dir Game            # fox.script component + Door_test.lua
FoxProject test                           # run the *_test.lua unit tests headless
FoxProject check                          # validate project.json, scripts and scenes
FoxProject eval "vec3(1, 2, 3):length()"  # evaluate Lua in a headless session
FoxProject api                            # regenerate the API reference after changing bindings
FoxProject publish                        # standalone game in out/Publish/<ProjectName>/
FoxProject upgrade                        # rewrite legacy unversioned scenes as FoxLevel v2
```

The API reference, `Engine/Scripts/types/fox.lua`, is engine-owned and generated from the C++ bindings. Open the repository with the Lua language server (e.g. the VS Code "Lua" extension) for completion and type checks; when opening an external project alone, add `<engine-root>/Engine/Scripts/types` to LuaLS `workspace.library`. `publish` copies the player as `<ProjectName>.exe` with its DLLs, shaders, scripts, and the published scenes with their cooked meshes and textures. Its default output is inside the selected project; `--out` is relative to the invocation directory. Publish from a Release build to distribute; target machines need the Microsoft Visual C++ x64 redistributable. See `AGENTS.md` (Scripting) for the full model.

## Dependencies (via vcpkg)

| Library | Purpose |
|---------|---------|
| assimp | Mesh import (FBX, glTF, OBJ) |
| imgui | Editor and debug UI (Vulkan + SDL3 backend) |
| shader-slang | Compiles the HLSL shaders to SPIR-V |
| vulkan-loader, vulkan-memory-allocator | Rendering |
| sdl3 | Window, input, gamepads, system dialogs |
| directxtex | DDS/HDR texture loading, BC compression |
| nlohmann-json | Scene descriptor serialization |
| lua | Scripting runtime (Lua 5.4) |
| sol2 | C++ ↔ Lua bindings |

## Project Structure

```
FoxEngine/
├── Engine/              # Static library (FoxEngine.lib)
│   ├── Shaders/         # HLSL shaders (loaded directly at runtime)
│   ├── Scripts/         # Lua runtime prelude + generated API reference (types/fox.lua)
│   ├── include/Engine/  # Public headers (SE:: namespace)
│   │   ├── Core/        # Platform, logging, clock, project settings
│   │   ├── Renderer/    # Graphics pipeline, mesh, materials, post-processing
│   │   ├── Physics/     # Collision, dynamics, raycasting
│   │   ├── Input/       # Keyboard, mouse, gamepad
│   │   ├── Scene/       # Entity, components, camera, scene loading
│   │   ├── Scripting/   # Lua script system
│   │   └── Assets/      # Asset manager, resource cache
│   └── src/             # Implementation (mirrors include/; Lua bindings in Scripting/Bindings/)
├── Player/              # Generic game executable (FoxPlayer.exe)
├── Editor/              # Level editor (FoxEditor.exe)
├── Projects/Showcase/    # Canonical sample game
│   ├── project.json     # Startup scene, scenes, autoloads, input, window
│   ├── Assets/          # Models, textures, Scenes/, Scripts/, Particles/
│   └── Cache/           # Project-local cooked meshes (ignored)
├── Tests/Fixtures/      # Test scenes and Assets/TestFixtures/ importer data
└── Tools/               # FoxProject (project CLI), FoxCook (meshes and textures)
```

## Scene Format

Scenes are JSON files in `Assets/Scenes/`, normally written by the editor: level settings plus a list of entities. `Projects/Showcase/Assets/Scenes/` holds examples.

```json
{
  "format": "FoxLevel",
  "version": 2,
  "name": "My Scene",
  "settings": { "environment": { "skyMode": "procedural", "iblIntensity": 1.0 } },
  "entities": [
    { "id": "0000000000000001", "name": "Main Camera",
      "components": { "camera": { "eye": [0, 2, -9], "yaw": 0, "pitch": -6, "primary": true } } },
    { "id": "0000000000000002", "name": "Sun",
      "components": { "directionalLight": { "elevation": 60, "azimuth": -135, "intensity": 1.0 } } },
    { "id": "0000000000000003", "name": "Brazier",
      "actor": "Assets/Scripts/Actors/Brazier.lua",
      "components": { "transform": { "position": [3.5, 0, 2] } } }
  ]
}
```

## License

MIT License — see [LICENSE](LICENSE) for details.

The default build also downloads NVIDIA's NRD denoiser, which has its own licence: a game that ships with it must credit NRD and show NVIDIA's marks, with their approval. Configure with `-DFOX_NRD=OFF` to build without it.
