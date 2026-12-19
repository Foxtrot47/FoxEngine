# Repository Guidelines

## Project Overview

A from-scratch DirectX 11 engine on Windows. Forward PBR renderer with HDR pipeline, custom physics, Lua scripting, and ImGui tooling including a level editor. A game is `project.json` + scenes + Lua scripts, run by the generic `FoxPlayer` executable and shipped with `FoxProject publish`; no game code is compiled. Built with C++17/MSVC, CMake, vcpkg dependencies.

## Build & Run

```powershell
cmake -B build -S . -DCMAKE_TOOLCHAIN_FILE=path/to/vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build --config Debug
# Game:    build/Player/Debug/FoxPlayer.exe [--project <dir>] [--scene bistro.json]
# Editor:  build/Editor/Debug/FoxEditor.exe [--project <dir>]        (F5 plays the open level)
# Project: build/Tools/FoxProject/Debug/FoxProject.exe [--project <dir>] help
```

Source-tree default: `Projects/Showcase/project.json`; CMake `FOX_DEFAULT_PROJECT` can select another default. FoxPlayer, FoxEditor, FoxProject and FoxCook accept `--project <directory-or-project.json>` (or `--project=<path>`). Selection order: explicit path, project beside the executable, nearest `project.json` above cwd, configured default. Invalid explicit paths fail. The selected project becomes cwd; `Assets/...` and `Cache/Meshes` stay project-relative.

Engine resources are separate: `SE::EnginePath("Engine/...")` / `EnginePath("ThirdParty/...")` resolve from `GetEngineRoot()`, discovered above the executable then from the configured source root. ShaderLibrary resolves relative shader paths centrally, only on cache misses. API stubs always remain engine-owned. Published games include their own `Engine/` resources and select their adjacent `project.json` without relying on the checkout.

New `.cpp` files in `Engine/src/` are auto-discovered by `GLOB_RECURSE` — no need to edit CMakeLists, but you must re-run CMake configure for them to be picked up.

**Shader/asset/script iteration**: Edit shaders in `Engine/Shaders/` or assets/scripts in the selected project's `Assets/` and re-run the exe; no rebuild needed. Lua scripts hot reload while FoxPlayer or editor Play mode runs. Only C++ changes require a build.

## Architecture

- **Engine/** — Static library (`FoxEngine.lib`). All code in `namespace SE {}`.
- **Player/**: `FoxPlayer.exe`, the generic game executable: loads `project.json`, its startup scene and scripts. Holds no game logic; `FoxProject publish` ships it as `<ProjectName>.exe`.
- **Editor/**: `FoxEditor.exe` level editor with Play mode, Console, script property editing and an MCP server on `127.0.0.1:47800/mcp` (`.mcp.json`; inspect, edit, screenshot, play and drive input from an agent; `--mcp-port`/`--no-mcp`; see `Editor/README.md`).
- **Tools/FoxProject/**: Headless project CLI: API stubs, Lua tests, validation, REPL, scaffolding, publish (see Scripting).
- **Engine/Shaders/** — HLSL files loaded directly from source at runtime via `D3DCompileFromFile`.
- **Engine/Scripts/**: Lua runtime prelude (`fox/runtime.lua`) and the generated LuaLS API reference (`types/fox.lua`).
- **Projects/Showcase/**: Canonical sample game: `project.json`, `Assets/` (including game scripts/tests), and ignored `Cache/`.
- **Tests/Fixtures/**: Test-only scenes and importer assets, isolated from game content. LevelAssetTests runs sample-content checks in `FOX_DEFAULT_PROJECT`, then importer/async checks in the fixture directory.

### Renderer Pipeline (forward-only)

1. `ForwardPipeline::Begin()` → caches view/proj, extracts frustum
2. `SubmitMesh()` → frustum cull the mesh, then each submesh's own AABB; push one queue item per visible submesh (sort depth = its bounds centre)
3. `Flush()` → opaque/cutout submeshes submitted ≥ 4 times with identical GPU bindings (same mesh, submesh, MaterialCB bytes, textures, alpha mode, permutation) draw first as one `DrawIndexedInstanced` each (transforms in VS t29); the rest sort (opaque front-to-back, transparent back-to-front), bind per-draw state, draw. Shadow passes cull mesh then submesh AABBs via `ShadowBatcher` (instanced opaque 12 B/vert position-only `PS = nullptr` fast-Z, then two-sided cutout/billboard)
4. Post-process chain: **Contact Shadows → GTAO/SSAO → Volumetric Fog → TAA/FSR → Motion Blur → Bloom → FXAA → ToneMap → Present**

### Key Classes

| Class | Responsibility |
|-------|---------------|
| `Renderer` | D3D11 device, swap chain, surface management |
| `ForwardPipeline` | PBR shading, vertex layout, transform/material CBs, render queue |
| `LightEnvironment` | Directional + point light state (b1, b2 cbuffers) |
| `CascadedShadowMap` | Stabilized 4-cascade `D16_UNORM` directional CSM (bounding-sphere texel snap, pancaking, `512²` probe-capture mode) |
| `LocalShadowAtlas` | Unified `2048²` `D32_FLOAT` Reversed-Z local shadow atlas (spot + up to 8 point lights, hardware PCF, frustum culling, static tile caching) |
| `ShadowBatcher` | Shared instanced shadow draw executor (position-only `PS = nullptr` fast-Z opaque vs cutout/billboard, `MAP_WRITE_NO_OVERWRITE` ring, far small-caster cull) |
| `ContactShadows` | Near-field screen-space contact shadows ray-marched along `LightDir`, scaled by RT1 direct-sun fraction (project `graphics.shadows.contactShadows`, Lua `fox.graphics.contact_shadows`) |
| `SpotLight` | Spot light cone/attenuation parameters (b5; shadow tile in `LocalShadowAtlas`) |
| `VolumetricFog` | Single-scattering fog, god rays, IBL ambient |
| `MotionBlur` | Velocity-buffer motion blur (tile/neighbour max, depth-aware gather); project `graphics.motionBlur`, Lua `fox.graphics.motion_blur` |
| `Bloom` | Dual Kawase blur chain |
| `ToneMap` | Reinhard/ACES, GPU histogram auto-exposure in absolute EV100 (`AutoExposure.hlsl`; on by default, `exposure` is then a bias; scene radiance → cd/m² through `ToneMap::k_nitsPerUnit`, the sun-intensity-2.6 = 100,000 lux convention; metered before bloom as the mean of the 50th–95th percentile band, depth-weighted so geometry within ~1.2 m of the camera, such as a cockpit, barely counts; clamped to project `graphics.toneMapping.minEV100`/`maxEV100` (default −5/20: the eye adapts down to a moonlit night, anything darker goes darker); exposes to mid grey plus a compensation curve over EV100, `graphics.toneMapping.exposureCurve` `[[ev100, ev], ...]` (≤ 8 points, default based on 0.75 × Krawczyk et al. 2005's key value, darkened below EV100 6: −0.4 on a night street at EV100 8, −4.0 under full moonlight at −3); `graphics.toneMapping.autoExposure: false` for a fixed `exposure`; editor stats and MCP `editor_status.stats.exposure` show metered/adapted EV100 and compensation). Pre-exposure: `ToneMap::BeginFrame` returns this frame's P (the read-back exposure); every HDR writer (Basic, sky, particles, fog) outputs radiance × P so physical night radiance stays in half-float range; the procedural sky and IBL maps are stored at their own scale (`EnvironmentLighting::GetStorageScale`, rebuilt beyond 3 stops of drift), probes at their capture P, TAA/FSR rescale history by P; the meter and tone map divide P back out. Self-lit content (emissive, sun/moon discs, unlit particles) uses `ToneMap::SelfLitScale`: above the exposure of EV100 12 only (P / ref)^weight of the extra exposure applies (emissive weight 0.1 by default, `meshRenderer.emissiveExposureWeight`), so lamps stay lamps on a dark frame; stars stay physical (× P) so they track the sky through adaptation. Low-light Purkinje shift by EV100 (`purkinje` default 0.6) |
| `EnvironmentLighting` | Exact cosine-convolved irradiance (with average luminance readback), filtered-importance-sampled GGX specular IBL, BRDF LUT; shares `skyIntensity` & `skyRotation` with `SkyboxRenderer` |
| `ReflectionProbes` | Box-projected reflection probes from level `settings.reflectionProbes` (max 8): 128² HDR cube capture at load or on editor Recapture (under the procedural sky also every 5° of sun movement, scaled in between by the global sky's brightness change since the capture), equirect + GGX prefilter into a probe array (b9, t28) |
| `SSAO` | Legacy hemisphere-sampling AO with bilateral blur, kept as the alternative technique |
| `GTAO` | Ground-truth AO (Jimenez 2016, after XeGTAO): view-Z mip chain, 2-slice horizon search with Hilbert/R2 spatio-temporal noise and an analytic cosine-weighted arc integral, temporal accumulation (linear unclamped visibility, reprojected through the velocity RT with the TAA/FSR jitter delta and a Catmull-Rom fetch, depth-rejected in the previous camera space and neighbourhood-clipped; `temporalFrames`, 1 = off; contrast power applied after accumulation), edge-aware 3×3 denoise (0–3 passes, default 1), multi-bounce, multiply composite weighted down where the sun lights the pixel (normal RT alpha; `directLightAO`); noise rotates every frame; `SceneRuntime::aoEnabled` / `aoTechnique` (editor dropdown SSAO/GTAO, default GTAO), the `ssao`/`gtao` parameters are project settings (`graphics.ambientOcclusion`); Lua `fox.graphics.ambient_occlusion` toggles AO |
| `FXAA` | Post-process anti-aliasing |
| `ParticleSystem` | GPU compute emit/update, billboard render, flipbook atlas, soft particles |
| `ShaderLibrary` | Compile + cache shader permutations |
| `RenderStateCache` | Deduplicate blend/raster/depth-stencil states |
| `GpuProfiler` | Timestamp-query GPU timings per render scope (4-frame ring, no-flush readback, EMA); `SceneRuntime::GetGpuTimings()`, editor stats overlay and MCP `editor_status.stats.gpu_ms` |
| `AssetManager` | Path-keyed cache, ref-counted handles |
| `ScriptSystem` | Lua session: sandboxed VM, script instances + lifecycle, coroutines, hot reload, REPL, tests, API stub generation |
| `Vehicle` | Wheeled vehicle on a Jolt chassis body: suspension on an unsprung wheel mass with a radial tire spring/damper, a per-wheel contact grid interpolated through each step (kerbs and bumps reach the tire as it rolls), surface grip/rolling resistance/sink, slip-curve tires (`TireModel`) and a ride-height/rake/yaw aero map (`AeroModel`) from LMU data, ABS/TC, engine + gearbox, LSD (`Engine/Physics/Vehicle/`) |
| `SurfaceTable` | Ground surfaces (`Engine/Physics/Surface.h`): process-wide `SurfaceId`s interned from names, carried per triangle by mesh colliders and per body by boxes/kinematics, reported by `RaycastHit::surface`; a level's FoxSurfaces table gives them grip, procedural bumps, rolling resistance, sink, type and track-limit legality |
| `TrackNav` | AI track corridor (`Engine/AI/TrackNav.h`): a level's FoxTrack centreline resampled to 2 m stations with (s, lateral) projection, legal/kerb/drivable/wall edges probed from the colliders' surfaces at load, corners by type, pit lane and source reference lines; `SceneRuntime::track`, Lua `fox.track` |
| `VehicleEnvelope` / `RacingLine` | A car's limits measured by driving its own physics (`Engine/AI/VehicleEnvelope.h`: lateral, full-throttle and full-brake acceleration over speed; kerb crossings classed ride/touch/avoid) and the racing lines planned against them per track (`Engine/AI/RacingLine.h`: optimal, geometric, tight, with a quasi-steady speed profile); `SceneRuntime::RequestRacingLines`, cached in `Cache/AI` |
| `AudioDevice` / `VehicleSound` | XAudio2 output with a mastering limiter and X3DAudio placement (distance, cone, Doppler); per-vehicle engine loop crossfades driven by rpm/throttle/speed curves, starter and shift sounds, interior/exterior banks by listener position (`Engine/Audio/`) |
| `Project` | `project.json` loading/validation, published scene list |

### Constant Buffer Layout (Basic.hlsl)

| Slot | Name | Contents |
|------|------|----------|
| b0 | TransformCB | Model, View, Projection, PrevModel, ViewProjNoJitter, PrevViewProj (row_major), InstanceBase, UseInstances (1: Model/PrevModel from the t29 instance buffer at `InstanceBase + SV_InstanceID`) |
| b1 | LightCB | LightDir, IBLIntensity, LightColor, CameraPos, LightViewProj (bound to VS and PS: billboards face `CameraPos`) |
| b2 | PointLightCB | PointLight[8] (pos, radius, color, per-face atlas tile indices), NumPointLights |
| b3 | MaterialCB | AlbedoTint, RoughnessScale, Metallic, Unlit, DebugShadow, AlphaCutoff, emissive, workflow, OcclusionStrength, per-slot UV set/scale/offset (`SlotST`, `SlotUVA/B`, UV set 3 = world X/Z), slot flags, tint/detail params (`TintParams.w` = `1 / detailAlbedoNeutral` overlay neutral), terrain layer scales and params (`TerrainScale`, `TerrainParams`, `TerrainParams2`, `TerrainST`), clearcoat params (`Clearcoat`, `ClearcoatST`, `ClearcoatUV`), `ExtraParams` (x = 1 cylindrical billboard, read by the VS; y emissive exposure weight; b3 is bound to VS and PS) (`MaterialParamsCBData` mirrors it, size asserted) |
| b4 | ForwardShadowCB | FrameIndex, CutoutDitherWidth (temporal cutout dither), PreExposure (lit output multiplier), EnvDecode (1 / global IBL storage scale), SelfLitRefExposure |
| b9 | ReflectionProbeCB | ProbeCenter[8], ProbeExtents[8] (xyz half extents, w blendDistance), ProbeInfo (x count, y mip count, z radiance scale: global sky brightness now / at capture) |

### Texture Slots (Basic.hlsl)

| Slot | Texture |
|------|---------|
| t0 | Albedo |
| t1 | Roughness |
| t2 | Normal map |
| t3 | Directional shadow map |
| t4 | Diffuse irradiance |
| t5 | Unified Reversed-Z local shadow atlas (`Texture2D`, spot + point tiles, hardware PCF on s2) |
| t6 | Local shadow tile metadata (`StructuredBuffer<LocalShadowTile>`, VP/UV rect/bias per tile) |
| t7 | Metallic map |
| t9 | Emissive map |
| t10 | Prefiltered specular environment |
| t11 | BRDF integration LUT |
| t12 | Optional planar reflection |
| t13 | Occlusion (glTF `occlusionTexture`; multiplies IBL ambient only) |
| t14 | Detail albedo (`extras.fox.detailAlbedo`, overlay scaled by `1 / neutral`, default ×4.59 around sRGB mid-grey) |
| t15 | Detail normal (`extras.fox.detailNormal`, UDN blend) |
| t16–t19 | Terrain layer albedo A–D (`FOX_TERRAIN` permutation; alpha = roughness when `albedoAlphaIsRoughness`) |
| t20 | Terrain splat (layers B, C, D lerp over A by R, G, B) |
| t21 | Terrain overlay (colour multiply, weighted by strength × alpha) |
| t22–t25 | Terrain layer normal A–D |
| t26 | Clearcoat factor (`KHR_materials_clearcoat` `clearcoatTexture`, R channel) |
| t27 | Clearcoat roughness (`KHR_materials_clearcoat` `clearcoatRoughnessTexture`, G channel) |
| t28 | Reflection probe array (Texture2DArray, 8 slices of 256×128 equirect, 8 GGX mips; box-projected, weighted over t10) |
| t29 (VS) | Instance buffer (`StructuredBuffer<InstanceData { Model; PrevModel; }>`, instanced forward/planar draws) |

## Scripting

Lua 5.4 bound with sol2. Each session (a FoxPlayer run, an editor Play session, a headless `FoxProject` command) gets its own sandboxed VM. The C++ entry point is `SE::ScriptSystem` (`Engine/include/Engine/Scripting/ScriptSystem.h`).

### Script Model
- A script is a module under `Assets/Scripts/` returning a class. `require("Game.CameraMath")` loads `Assets/Scripts/Game/CameraMath.lua`.
- **Actors** are the only level objects with behaviour. An actor class is `fox.actor { base = ..., components = { ... }, properties = { ... } }`: each component (`mesh`, `point_light`, `particle_emitter`, `box`, `sphere`) becomes a child entity exposed as `self.<name>` (`fox.ActorComponent`). Static entities (meshes, lights, primitives, empties) take no `scripts` or `properties`; the loader rejects them.
- `box` and `sphere` are rendered shapes and colliders: `color` (albedo 0..1, default 0.8 grey), `emissive` (linear HDR glow, default 0; above 1 blooms) and `cast_shadows` style them, `visible = false` keeps only the collider (triggers, invisible walls) and `collision = false` keeps only the shape (view models, decoration; a `dynamic` body needs collision). They render through the mesh path, so shadows, reflections, motion vectors and editor picking apply. `surface` names the collider's ground surface in the level's surface table (wheel grip, bumps, track limits; `Assets/Scenes/monza.json` builds its road and kerbs this way).
- A placement names its class in `actor`; its `transform` is the actor root, other `components` keys override per-component fields by name (any key except `name`/`type`), `properties` override class properties, and `scripts` adds `fox.script { properties = { ... } }` components that run after the class instance. Levels store only overrides; defaults come from the class, so changing one updates every placement without an override:
  ```json
  { "id": "0000000000000005", "name": "Brazier Right",
    "actor": "Assets/Scripts/Actors/Brazier.lua",
    "components": { "transform": { "position": [3.5, 0, 2] }, "light": { "color": [0.6, 1.4, 2.8] } },
    "properties": { "brightness": 1.5 },
    "scripts": [ { "script": "Assets/Scripts/Examples/Bobber.lua", "properties": { "amplitude": 0.6 } } ] }
  ```
- Scripts create actors at runtime with `fox.world.spawn(class_or_path, { position = ..., properties = ..., components = ... })`; spawned actors are not saved. `fox.world.actors(class)` and `fox.world.destroy(actor)` complete the set. `Projects/Showcase/Assets/Scenes/actors.json` is the reference scene.
- Level transforms use `rotationDegrees` (the Lua side spells it `rotation`); the loader warns about any other transform key.
- `Projects/Showcase/Assets/Scenes/shooting_range.json` is the gameplay reference: `Actors/FirstPersonPlayer.lua` (walk/sprint/jump on `fox.character`, mouse and gamepad look, a render-only box view model, ballistic-aimed `Actors/Projectile.lua` shots, crosshair HUD) among dynamic `Crate`s, `Block` geometry and `Target` plates (`on_hit` from a `Projectile`). An actor class that sets `controls_camera = true` owns the camera; `Game/PlayerController.lua` stands down while one exists.
- Actor classes are Lua, so `SceneRuntime` resolves every placed class on the main thread (`actorClassResolver`) before the level load worker starts; the worker then preloads their meshes. Unresolved classes log a level warning and the actor has no components.
- **Autoloads** (`project.json` `autoload`) have no entity, live for the whole session across scene loads and receive `on_scene_loaded(scene)`. Global game logic goes there (`Game/PlayerController.lua`, `Game/PauseMenu.lua`).
- Callbacks are optional methods: `on_enable`, `on_start`, `on_update(dt)`, `on_fixed_update(dt)`, `on_hit(hit)`, `on_late_update(dt)`, `on_gui`, `on_disable`, `on_destroy`, `on_reload`. Each frame runs coroutines → `on_update` → physics steps (`on_fixed_update`) → `on_hit` → `on_late_update` → `on_gui`.
- `on_hit(hit)` (`fox.Hit`: `entity`, `actor`, `part`, `other_part`, `position`, `normal`, `relative_velocity`, `speed`) runs on every script of the entity whose body starts touching another, once per pair until they separate. `PhysicsWorld` collects Jolt `OnContactAdded` on job threads and reports `PhysicsContact`s to `PhysicsStepListener::OnPhysicsContact` after `Step`. Resting pairs report again when they wake (filter on `hit.speed`); only pairs with a dynamic body touch, and `fox.character` is not a body, so it never reports.
- Keep state on `self`: module-level locals reset on hot reload. `self:start_coroutine(fn)` with `fox.wait(seconds)` / `fox.wait_frames(n)` sequences work across frames.
- `fox.time.scale` scales dt, physics and particles; 0 pauses them while `on_update` (with dt 0) and `on_gui` keep running.
- Input goes through actions declared in `project.json` `input` (`"jump": ["Space", "Gamepad.A"]` → `fox.input.action_pressed("jump")`); key names are the `fox.Key` alias.
- `fox.ui` (ImGui) works only inside `on_gui`.
- Reference assets as literal `"Assets/..."` strings: publish scans script literals to ship them.

### Vehicles
A vehicle definition (`Assets/Vehicles/<Car>/vehicle.json`) holds the physics (chassis, axles, engine, gearbox, differential), a `layout` file with wheel positions and the collision hull, `tires` and `aero` model files, and a `visual` block naming the body, four wheel meshes (spin with the wheel) and optional four `spindles` (brake calipers: steer and follow the suspension, no spin), all modelled in vehicle space with wheel parts around their wheel center. Vehicles are runtime state, not level objects: `fox.vehicle.spawn(path, position, yaw)` queues the async mesh load (spawns load one after another, so a grid of the same car imports its meshes once) and returns a `fox.Vehicle` handle whose `ready` turns true when it can be driven. The handle exposes `set_input(throttle, brake, steer, handbrake)`, gearbox/aid controls, speed/rpm/gear telemetry and reset; the next scene load removes every car. `SceneRuntime` renders the chassis, wheels and spindles in the shadow, reflection and lit passes with motion vectors. `Projects/Showcase/Assets/Scripts/Actors/CarSpawn.lua` is the reference: a placement that spawns a car, drives it with the `drive_*` actions and owns a chase camera/HUD (`Assets/Scenes/monza.json`); publish ships a definition's layout, tires, aero, visual and lamp meshes when a script literal names its JSON.

`Assets/Vehicles/Porsche911GT3R/` (LMU 992 GT3 R 2026, Manthey #92 livery) is generated by `Tools/External/LMU/import_lmu_vehicle.py <raw_dir> <livery.veh>` from files extracted from Le Mans Ultimate `.mas` archives: it reads the `.gen` instance tree and GMT meshes directly (not the GLB export), bakes LMU materials and the livery to glTF 2.0 metallic-roughness with one primitive per material, writes BC-compressed DDS textures with mip chains and `layout.json`. `vehicle.json` chassis, suspension, engine and gearbox are hand-authored from the car's `.hdv`/engine files (see its `_notes`).

Tires and aero come from the car's LMU data: `Tools/External/LMU/export_lmu_physics.py <raw_dir> --hdv <file.hdv> --out <vehicle dir>` writes `tires.json` (`.tbc` slip-curve tire at the default compound, grip scaled by `AIGripMult`) and `aero.json` (`.hdv` aero map at the default setup, or the setup given with repeated `--set <section>.<key>=<index>` overrides of the `.hdv`'s setting indices: front wing height LUT, rear wing, body, diffuser; ride-height, rake, yaw and stall effects), both referenced from `vehicle.json`. The Porsche's `vehicle.json` and `aero.json` follow an LMU garage setup (springs, anti-roll bars, dampers, ride heights, camber, rear wing 10.3 deg, diff preload, brake bias and pedal force; the `_notes` list the settings and how each maps), not the `.hdv` defaults. HDV aero coefficients are force per ρv², so FoxAero's Cl·A/Cd·A (per ½ρv²) are twice the HDV numbers (`RF2_COEFFICIENT_SCALE`); wing polynomials take the setting's value, not its index. Not modelled: tire temperature, pressure, wear, wet grip, aligning torque, rim contact, soft-ground (terrain spring/damper) compliance, drafting. Tires also carry `verticalDamping` (`.tbc` `Damper`); axles an `unsprungMass` (estimated 42/48 kg for both cars). `VehicleTests` prints a real-life check.

`Assets/Vehicles/Ferrari488GTEEvo/` (LMU Ferrari 488 GTE Evo 2023, AF Corse #21 Le Mans livery `21_AFCorsefdf53f44.veh`) comes from the same importer with `--out`. `CarSpawn.lua` defaults to the Porsche, which is also the `VehicleTests` reference.

Vehicle cameras: an optional `cameras` block in `vehicle.json` (`{ "driver": [x, y, z], "bumper": [x, y, z] }`, vehicle space, +X right, +Z forward) places the in-car views; `car:camera_mount(name)` returns the world eye position, chassis forward and chassis up (the onboard views roll with the chassis through banked corners). `CarSpawn.lua` cycles chase, bumper, driver and two fixed track-side cameras (near and far long-lens, re-placed ahead of the car with a ground raycast once it has passed) with the `drive_camera` action (C, right stick click); a car without a mount skips that view. The audio listener follows `fox.camera`, so the track-side views test distance falloff, Doppler and the driver view's interior bank. There is no reverb or room model: sound is 1/d attenuation, cone, Doppler and the inside/outside banks.

Vehicle mirrors: an optional `mirrors` list in `vehicle.json` (`{ "name", "position": [x, y, z], "normal": [x, y, z], "aim": [x, y, z], "size": [width, height], "outline": [[right, up], ...], "resolution": px, "reflectivity": 0.9 }`, vehicle space, normal facing the driver, up = the vehicle's up; `outline` is optional: the glass's shape as up to 32 corners in metres from `position` (pixels outside it are not drawn, so the body's own bezel shows; the Porsche's are the convex hulls of LMU's MIRROR surfaces from `fit_lmu_mirrors.py`; without it the whole rectangle is drawn); `aim` is optional: the normal of the plane the reflection is computed on, for a mirror the driver has adjusted away from its glass plane, e.g. the Porsche's centre mirror aimed straight back through the cage, the glass staying on `normal`, with the image mapped onto it through the corners' sight lines) makes flat working mirrors, as LMU draws its rear-view and side mirrors. While the camera is within 3 m of a mirror, in front of it and looking at it, `SceneRuntime::RenderMirrorViews` renders the scene from the camera's reflection through the rectangle (an off-axis frustum whose near plane is the mirror plane, into an HDR target sized by `resolution`; the shadow cascades and the planar reflector stay the main view's) and `DrawMirrors` puts that image on the rectangle (`MirrorRenderer`, `Mirror.hlsl`) before the rest of the lit pass, so glass in front of it still blends. Other cameras see the body's own glass. A mirror costs one scene render per frame while active (stats scope `mirrors`). `Tools/External/LMU/fit_lmu_mirrors.py <raw_dir> <livery.veh>` fits the entries from the car's `*_mirror_in.gmt` meshes (curved glass becomes its chord plane; a mesh can hold other MIRROR surfaces such as a display, so paste only the glass). `MirrorTests` checks the reflected-camera mapping.

Vehicle lights: optional `headlights` and `taillights` lists in `vehicle.json` (`{ "position": [x, y, z], "direction": [x, y, z], "color", "intensity", "range", "innerAngle", "outerAngle", "shadowBias", "volumetricIntensity" }`, vehicle space, angles are half-angles from the beam axis) become spot lights that follow the chassis (`SceneRuntime::GatherActiveSpotLights`, shared with the scene's spot lights: at most `SpotLight::k_maxSpotLights` = 8 at once, each with a `LocalShadowAtlas` tile). Spot irradiance is `color × intensity × cone × (1 − d/range)²` with no inverse-square, so headlight intensities are small (about 0.01: 1 unit ≈ 38,500 lux, the sun-2.6 convention; the Porsche and Ferrari use 0.012 at range 110) and `volumetricIntensity` (the fog's in-scatter is inverse-square, so far weaker) is large (60); only the first active spot feeds `VolumetricFog`. `taillights` default to a red, short, wide spot behind the car (intensity 0.01, range 8). An optional `lamps` list (`{ "role": "head" | "tail" | "brake", "mesh": "lamps_head.gltf", "color": [r, g, b], "intensity": 30 | 9 | 8, "offLevel" }`, at most 4) draws emissive lamp meshes with the chassis: BLEND materials whose emissive texture is the lamp at full brightness; `SceneRuntime::UpdateVehicleLamps` multiplies `emissiveIntensity` per frame (`head`: 1 with the headlights on, else the lamp's `offLevel`, default 0.15 for `head` as LMU keeps the LED modules glowing; `tail`: the tail light bar, 1 with the headlights on or the brake pedal pressed; `brake`: the corner lamps and the bar at brake brightness, 1 only while the brake pedal is pressed) and skips a lamp that is off; lamps cast no shadows. The taillight spots are 0.2 with the headlights on and 1 while braking. `fox.Vehicle.headlights` switches the whole set (default on when the car has lights); `CarSpawn.lua` turns it on below 8° sun elevation until the driver presses `drive_headlights` (L). `import_lmu_vehicle.py` writes `lamps_head`/`lamps_tail`/`lamps_brake` from LMU's `HLIGHT*`/`BLIGHT*` glow meshes (the tail bar is `BLGLO_992_TLIGHTS`, which the GMT material reader returns nameless; `BLGLO_992_00` is the dim tail state and `_02` the brake state) and prints the car's `Light=` blocks in engine space; both cars have the full set (the Ferrari's glow is one atlas, `F488_LightGlow_ALBA_`: `_01` headlights, `_00` the dim tail ring, `_02` the brake ring; its brake quads serve the tail and brake lamps). Extract a car's raw files with lmu-gamerip `tools/extract.py mas <car.mas> -o <dir>` first (the `car-upgrade.mas` of a later version adds files).

Vehicle sound: `vehicle.json` `"audio": "Audio/audio.json"` names a FoxVehicleSound 2 file (`VehicleSound`, XAudio2 through `AudioDevice`; a car without it, or a machine without an audio endpoint, runs silent) with `outside` and `inside` banks of looped `engine` samples (`loopStart`, emitter position/direction/cone, volume and pitch curves over `rpm`, `throttle` or `speed`), looped `transmission` samples (the straight-cut gear whine: curves over `transmissionRpm`, the gearbox output shaft, and `transmissionTorque`, N·m through the clutch and negative on the overrun, so it sounds under power and engine braking but not in neutral; a loop with `"gear": n` plays only in that gear, -1 reverse), `tires` skid loops (LMU's `skid` event, one surface only: the road branch; inside, one loop per wheel with `"wheel": 0..3` = FL, FR, RL, RR, outside one loop on the fastest-sliding wheel (mean force); volume and pitch curves over `slipSpeed` (m/s, the tread's slide speed on the road, `WheelTelemetry::slideSpeed`), `availForce` (N, the tire's peak lateral force at its load, `WheelTelemetry::availableForce`) and `abs` (0..1, ABS intervening, filtered); there is no terrain type, so grass and gravel squeal like asphalt), and `starter`/`shiftUp`/`shiftDown` one-shot events. An event is a list of choices (`{ "options": [clips], "silent": n }`) that all play together, each picking one option or nothing uniformly from options + silent: the GT3 R's upshift is the shift clunk, a backfire pop and, on one shift in four, the paddle pump. `Tools/External/LMU/export_lmu_audio.py <raw_dir> --snd <car>-snd.json --out <vehicle dir> [--shared <dir>]` converts the car's LMU sound description and WAVs (the `ignition` hum with the engine loops; the `transmission` event, with a `gear`-keyed multibank giving one loop per gear; each `random` node becomes a choice, its empty options silent outcomes); the generated `Audio/` is gitignored (proprietary), and publish ships the sound file and the samples it names when present. Both cars' whine is inside bank only, as in LMU. The outside shift sound (`GT3_SHIFT_EXT.WAV`, `LMP_SHIFT_EXT.WAV`) and the cockpit ignition hum (`GT3_`/`LMP_IGNITION_IN.WAV`) live in the encrypted shared `Core/Sounds/Default.mas`: dump it through the running game (lmu-gamerip `tools/dump_mas_entries.py --mas "Core/Sounds/Default.mas" --out out/sounds_Default_dec`, then reload the session) and export with `--shared <that dir>`. The dump stops early once the session's archive object changes; the LMP files were not dumped, but their encrypted entries are byte-identical to the GT3 ones (an archive-wide key), so they are copies of the GT3 files.

The inside bank plays while a script sets `fox.Vehicle.onboard_sound` (`CarSpawn` does for its bumper and driver cameras, the `vehicle.json` `"cameras"` mounts): head-locked, with no distance, panning or Doppler, and the inside clips' positions and cones unused. A recording of LMU's bumper cam matched the inside bank within ±2 dB per rpm band at cockpit loudness, so its onboard sound is head-locked too. Every other camera hears the outside bank placed in 3D. The Porsche is exported with `--loop-gain inside:992_GT3R_in_idle.wav:10`: against the stationary cockpit recording (neutral, so no gear whine) its idle was 10–13 dB quiet. The ignition hum is not the cause (it adds 0.3 dB at idle); the missing level is unexplained. The outside skid loop gets `--loop-gain outside:GT3_EXT_SKID_HARD.WAV:14` (`--loop-gain` applies to engine and tire loops): at LMU's own levels the chase-camera skid sat far below the engine; the 14 dB is a by-ear choice, not measured (the sample itself is as loud as the engine loops; LMU's curve is silent below a 9 m/s slide).

To check a car's sound against the game: `Tools/External/LMU/render_vehicle_audio.py <audio.json> --bank outside|inside --segment <rpm0>:<rpm1>:<seconds> --out <wav>` mixes the definition's engine loops offline the way `VehicleSound` does (same curves, loops, distance/cone model; no Doppler, effects, one-shots or transmission loops, which need drivetrain state), `--mix-table` lists the audible clips per rpm, and `compare_vehicle_audio.py <game recording.wav> <render.wav>` prints octave-band deltas per time slice and writes a side-by-side spectrogram. `record_loopback.py <out.wav> --seconds N --countdown S` records the game's own output (WASAPI loopback of the default device; needs `pip install PyAudioWPatch`); record with music off and the car alone, stationary in neutral at a fixed camera. Free revving needs no scripted sweep: `compare_vehicle_audio.py <recording> --track-rpm trace.csv` recovers rpm from the engine orders (throttle is inferred: on while rpm rises or near the limiter), `render_vehicle_audio.py --trace trace.csv` renders along it, and `compare_vehicle_audio.py <recording> <render> --trace trace.csv` compares per 1000 rpm and throttle state. Layered loops sum well above full scale (the outside bank peaks about +5 dBFS at the limiter rpm), so the mastering limiter works hard.

### Tracks
`Assets/Tracks/RoadAtlanta/` (LMU Road Atlanta 2026) and `Assets/Scenes/roadatlanta.json` are generated by `Tools/External/LMU/import_lmu_track.py <raw_dir> --shared <commonmaps_dir>` from the track's extracted `.mas` files (`.scn`, `.AIW`, GMTs, material JSON, DDS). GMT world space is engine space, so `.scn`/`.AIW` coordinates are used as-is; `Moveable` instances (ground ad and speed-limit signs) are modelled around the origin and placed at their GMT header pivot. Geometry is binned into 250 m cells per kind: `surface_*` (CollTarget asphalt, kerbs, grass, gravel: static mesh colliders), `scenery_*` (shadow casters), `ground_*` (terrain, lines, decals), `*_wide` (meshes over 1 km wide, kept whole); decal meshes (L2IBLROADDECAL road lines/details, `_DCA` skid marks) become BLEND mesh decals (`extras.fox.decal`, order = sortOffset); puddles and the asphalt `decalMap` layer are not reproduced and `collision.gltf` (the `.scn`'s invisible wall/armco/tyre proxies). Timing triggers, shadow-only proxies and animated instances (marshals, birds) are skipped. Track shaders are baked to one UV set: the albedo stage's UV scale or WorldPlanar mapping goes into the UVs, `_ALBR` alpha becomes roughness, cutout `_ALBA`/`_DCA` alpha becomes MASK (not clearcoat masks or `BLENDMASK=AlbedoA_A` palette masks). Trees and bushes (`L2IBLVEGETATION` camera-facing sprites) are cylindrical billboards: each quad keeps its four corners at the base point with the LMU UV_D offsets in `_BILLBOARD`, and the engine turns it about +Y toward the camera (and toward the light in shadow passes); crowd cards keep their authored facing and stay static quads. Parked vehicles, crowds, flags, tents and pit equipment use the game's shared `Core/Locations/Commonmaps.mas`, whose entries are encrypted with a cipher the extractor does not implement: lmu-gamerip `tools/dump_mas_entries.py` dumps them through the running game's own decrypt function, and `--shared` points the importer at that dump (without it those materials fall back to grey). The scene puts a `CarSpawn` on pole position (AIW grid slot 0, heading along the grid). Both importers share `Tools/External/LMU/lmu_assets.py` (GMT reader, LMU materials, texture and glTF writers).

`Assets/Tracks/` is gitignored (extracted LMU content is proprietary and about 1 GB): a fresh clone has `roadatlanta.json` listed in `project.json` but no track meshes, so `FoxProject check`, `publish` and the level tests that load every listed scene fail until the importer has been run locally.

Terrain grass (LMU `L2IBLTERRAIN`) blends four world-tiled layers per pixel by a circuit-wide splat map (UV_B, an affine map of world X/Z) and multiplies in a colour map (UV_C, a ribbon along the track). The importer writes each such material as a `<material>.foxmat` terrain sidecar (layers A–D with `worldScale`, splat on UV set 1, overlay with its UV set, `uvScale` and strength) referenced from `extras.fox.material`, and the engine blends it per pixel in the `FOX_TERRAIN` permutation of `Basic.hlsl` (B ← splat.r, C ← splat.g, D ← splat.b; the order is inferred, not decoded from the shader). Layer normals (`normalA` → layers A–B, `normalB` → C–D) are inferred too; pattern/mix maps and vertex colour are not reproduced.

Parked vehicles, trucks, trailers, fuel rigs, pit stands and awnings are painted per vertex from a palette texture: each vertex's UV_B picks a swatch, and the albedo's alpha masks where it multiplies in (`PaletteTint`: `L2IBLSTANDARDBLEND` `albedoAltMap` with `BLENDMASK=AlbedoA_A`, or `L2IBLCLEARCOAT` `detailMap` with `DETAILMASKING=AlbedoAlpha`). The importer samples the swatch per vertex into `COLOR_0` and marks the material `extras.fox.vertexTint = "albedoAlphaMask"`; the engine multiplies it in where the albedo alpha masks.

Ground surfaces: `settings.physics.surfaces` names a FoxSurfaces table (`{ "format": "FoxSurfaces", "version": 1, "surfaces": { "<name>": { "type": "road"|"runoff"|"kerb"|"grass"|"gravel"|"dirt"|"other", "grip", "bump": [amplitude, wavelength], "rollingResistance", "sink", "legal" } } }`, every key optional) and `settings.physics.floor.surface` one of its entries; glTF materials name theirs in `extras.fox.surface` (cooked into `.fxmesh`, collision triangles keep it). Wheels multiply tire friction by `grip` (load-weighted across the tread), feel the bump noise per sub-step at their contact points (averaged over the tire's enveloping length, 1.5× the contact patch from its deflection, so the tread swallows texture shorter than its patch; softened on yielding `sink > 0` surfaces), drag `rollingResistance` × load against the contact patch's motion and see the ground `sink` m lower (halved at speed; stationary/low-speed wheelspin on gravel/dirt digs a rut until the floor grounds out and beaches the car, while a moving car can drive through). `import_lmu_track.py` writes the track's table from its `.tdf` (`surfaces.json`: Dry grip, BumpAmp/BumpWavelen, Sink, Legal, saturating Resistance curve: grass ~0.077, gravel ~0.222; rumble strips are kerbs: Road Atlanta's flat `rmblflat`, ridged `rmblridge` with 4 cm bumps every 0.2 m, and `rmblrazor`), `Assets/Physics/surfaces.json` holds generic ones for hand-built levels. `VehicleTests` crosses painted, ridged and sausage kerbs and checks they ride, shake and throw the car in that order, and checks moving through vs beaching in gravel. Wheel rays skip every vehicle chassis (`Raycast(..., ignoreVehicles)`), so cars side by side never stand on each other's bodywork.

AI track corridor: `settings.ai.track` names a FoxTrack file (`{ "format": "FoxTrack", "version": 1, "name", "main": { "points": [[x, y, z], ...], "right", "up", "widths": [[legalL, legalR, drivableL, drivableR, wallL, wallR], ...] }, "pitLane": { same }, "lines": { "<name>": { "lateral": [...], "speed": [...] } } }`; `main` is the closed lap in driving order from the start/finish line, everything but `points` optional). `TrackNav` resamples it to stations every ~2 m (centripetal Catmull-Rom) with an orthonormal frame (`right` = up × forward, lateral positive to the right) and the centreline's signed curvature (±10 m window, positive turning right). Once the level's colliders exist, `SceneRuntime` probes every station with downward rays every 0.5 m out to 40 m per side and a horizontal ray at 0.6 m: the legal edge ends where the surface table's `legal` does, a kerb band (`type` kerb) right after it is kept with its surface, the drivable edge ends at a step up of 0.25 m (barrier), a drop of 1 m or no ground, and the wall is the horizontal hit on a steep face; edges are refined to 2 cm, then limited to change 0.3 m per m along s so side roads and paved junctions clip to small bumps (pit lane tapers pass). Stations without ground under the centreline keep the file's widths as hints. Corners are runs of curvature above 1/350 m (left below 1/500, same-direction parts within 20 m merged, under 10° dropped), numbered in lap order with their tightest radius, total angle and curvature-weighted apex: hairpin over 120° under 40 m, else slow under 60 m, medium under 130 m, fast; opposite-direction neighbours within 30 m (both under 130 m) are chicanes. `import_lmu_track.py` writes `Tracks/<track>/track.json` from the AIW (main loop from lap distance 0, `wp_perp` right, `wp_normal` up, `wp_width`/`wp_dwidth` hints, the pit lane branch, the `fastest`/`fast`/`block`/`left`/`right` paths as lines; `--track-only` rewrites just that and the scene's `settings.ai.track`); `Tools/track_from_blocks.py <scene> <track.json>` builds one for a level made of road blocks (`Assets/AI/monza_track.json`: the joints of Monza's `Road` blocks from the `Start Line`, 5793 m). The viewport's Show > Physics > AI Track (MCP `show_track`) draws the corridor near the camera: centreline white, legal edges green, kerbs red, drivable edges orange, walls magenta, corner bars and apex posts by type (hairpin red, slow orange, medium yellow, fast green), pit lane blue, start line cyan. Lua `fox.track` projects positions, samples points, edges, curvature and corners and reads reference lines. The probe also measures how uneven each kerb band is (`TrackKerb::height`): its step up from the road's own crossfall continued across it at the inner edge, or its highest lump above the chord across the band, whichever is larger, so a kerb that rises as a smooth incline away from the road (Road Atlanta's T3) counts as flat.

Racing lines: spawning a vehicle on a level with an AI track starts planning its lines; `fox.track.racing_lines(vehicle_json)` starts (or polls) planning a car's lines on the level's track on a worker thread (`SceneRuntime::RequestRacingLines`; "computing", "ready" or "failed" with the reason); `fox.track.racing_line(vehicle, name, s)` returns `{ lateral, speed }` and `racing_line_lap_time` the line's lap time. The car's envelope comes from driving its own `Vehicle` on a flat default-surface floor (`MeasureVehicleEnvelope`, about 5 s: full-throttle run to top speed, a lifted-off coast-down, back up and full braking, and a lateral-acceleration ramp at constant yaw-rate tracking at 11 speeds, which reproduces the skidpad results), saved per definition content (`Cache/AI/Vehicles/<car>.json`). Every kerb class on the track (surface and 2 cm height bucket) is crossed once at 100 km/h with the left wheels (`AssessKerb`): judged by what it costs the line, not by vibration: `gripRatio` is the mean cornering grip of the wheels on it (peak lateral force at their load × surface grip, 0 in the air) over the same on the road; `avoid` when the car is airborne over 0.15 s, the yaw rate passes 0.1 rad/s or grip falls under 70%; `touch` over 0.06 s, 0.04 rad/s or under 90%; else `ride` (Road Atlanta: every flat, razor and up to 4 cm ridged kerb rides). The bounds of the car's centre are the legal band with the outer tire on the line; a ridden kerb takes the outer wheels (the inner tire still on the line), a touched one 0.3 m of it, an avoided one none; walls and drivable edges limit them minus the car's half width; 0.1 m margin. Three lines are solved over cubic B-spline controls every 4 stations: `geometric` minimises curvature squared, `tight` mixes in distance (`tightWeight` 0.3), both a banded cyclic box QP (primal-dual active set); `optimal` starts from geometric and keeps every smooth bump (4 widths, 0.4 down to 0.05 m) that lowers lap time plus a steering-rate cost (100 s·m × ∫(dκ/ds)² ds, so wiggles that game the quasi-steady model cost more than they gain) by at least 1e-5 s. Lap time is a quasi-steady forward/backward speed profile on the line's curvature with banking, crests and dips (the non-aero share of grip scales with the normal load), gradients, a friction ellipse and the envelope's curves; the cornering limit uses the line's curvature averaged over the car's length (±2 stations) and the vertical load the track surface's vertical curvature smoothed to suspension scale (σ 10 m), independent of the line, and drive force is capped at the envelope's launch-to-grip ratio. Lines are cached per track name and car (`Cache/AI/<Track>/<car>.json`, keyed by the vehicle files, the probed stations, the kerb surfaces and the solver constants), kept across editor play sessions while the key holds, and `FoxProject publish` ships `Cache/AI`. The AI Track overlay (also drawn in play) shows each ready optimal line coloured by speed (red slow, through yellow and green, to blue fast). Road Atlanta, Porsche: optimal 76.5 s (geometric 81.6, tight 85.6; LMU's own AI runs its `fastest` path in 82.3 s at about 80% of this car's cornering envelope), one braking zone per corner; computing takes about 11 s in a Debug build (envelope 5 s, 10 kerb classes). `RacingLineTests` checks the envelope against the launch, braking and skidpad tests, the speed profile on a circle, kerb classes, the lines and driving phases on a stadium.

Driving phases and line assist: each station of a line's speed profile has a phase (`RacingLine::phase`, cached as one digit per station): by pedal: `brake` where the car must slow by more than lifting off gives (the envelope's coast-down curve, plus 1 m/s²), `throttle` (full) where it needs at least 90% of the range from lifted off to full throttle (also flat out at top speed), else `partial` (holding a corner's speed, feeding in power the tires cannot yet take in full on a corner exit, or a lift short of braking); runs shorter than 0.3 s merge into their neighbours (into braking when they border it), so each corner shows one braking zone. `fox.Vehicle.line_assist` (`RacingLineAssist`) paints chevrons 4 m apart along the car's optimal line from 4 m up to 3.5 s ahead (60–200 m), green full throttle, yellow partial throttle, red brake (each chevron takes the most common phase of the five stations around it). They are laid on the colliders by raycast once per line set, 4 cm above the hit, and drawn as lit transparent meshes (not mesh decals: through the decal pass's depth and raster state they broke into dashes) with a glow and no received shadows; they follow the first vehicle with it on. `CarSpawn.lua` turns it on by default (`line_assist` property) and the pause menu's Driving > Racing line toggles it.

A level `meshRenderer` with `"collision": true` builds a static mesh collider from its opaque submeshes; `"visible": false` keeps only that collider (invisible walls). `"emissiveIntensity"` multiplies the mesh's emissive materials (0 switches its lamps off) and `"emissiveExposureWeight"` (0..1, default 0.1) sets how physically its emission follows exposure; both are only written when not default. The editor's Show Colliders draws every mesh collider as wireframe (level meshes orange, at the pose they were added at load; actor meshes cyan) and makes collider-only meshes pickable.

### Runtime Guarantees
- `fox.*` module tables are strict: unknown fields raise errors, so typos fail loudly.
- Sandbox: no `io`, `load`/`loadfile`/`dofile` or `string.dump`; `os` keeps only `clock`/`time`/`date`/`difftime`, `debug` only `traceback`.
- Script errors are logged as `file(line)` with a traceback and never reach C++; the failing instance stops until its file is saved again. A single callback running longer than 5 s is aborted.
- Hot reload (development builds): loaded files are polled twice a second; changed classes are patched in place, instances keep `self`, new properties get their defaults and `on_reload` runs. When an actor class's component list changes, its live actors rebuild their parts in place (root, transform and `self` kept; `self.<name>` points at the new parts).

### API Reference and New Bindings
- `Engine/Scripts/types/fox.lua` (LuaLS `---@meta`) documents every binding and is **generated** from `Engine/src/Scripting/Bindings/Bind*.cpp`: never edit it. Opening the repo root with the Lua language server gives completion and type checks.
- Add bindings in the matching `Bind<Area>.cpp` through the `ScriptApi` builders: `api.Module(name, doc)` with `.Function(name, "(path: string, volume?: number) -> boolean", doc, fn)`, `.Property`, `.ReadOnly`; `api.Class<T>(name, doc)` for usertypes. Raise Lua errors with `Raise(fmt, ...)`. The signature and doc strings become the reference, so it cannot drift. Then run `FoxProject api` and commit the stub; `FoxProject check` warns when it is stale.
- The Lua-side API (`fox.script`, `fox.actor`, `fox.Script`/`fox.Actor` methods, `fox.wait`, `fox.test`, `fox.inspect`) lives in `Engine/Scripts/fox/runtime.lua`. CTest runs `FoxProject api --check`, so a binding change without a regenerated stub fails the suite.

### FoxProject CLI
`build/Tools/FoxProject/<Config>/FoxProject.exe` accepts `--project` before or after the command; without it, the nearest project above cwd or configured sample is used. Diagnostics print as `path(line): error: message`; exit codes: 0 success, 1 failures, 2 usage error. `api` reads/writes the engine's stubs, never a project's copy. Explicit `publish --out` paths are invocation-relative.

| Command | Purpose |
|---------|---------|
| `new <Name> [--dir <subdir>] [--actor]` | Create `Assets/Scripts[/<subdir>]/<Name>.lua` and `<Name>_test.lua`; `--actor` scaffolds a placeable `fox.actor` class instead of a `fox.script` |
| `test [filter]` | Run `Assets/Scripts/**/*_test.lua` headless (`fox.test.case`, `expect`, `expect_eq`, `expect_near`) |
| `check` | Validate `project.json`, every script and every scene, including actor classes, component overrides and property overrides of placements and script components |
| `eval <lua...>` | Evaluate Lua in a headless session (no window or scene) |
| `api [--check]` | Regenerate or verify `Engine/Scripts/types/fox.lua` |
| `publish [--out <dir>] [--clean]` | `check`, then write the standalone game |
| `upgrade [scene...]` | Rewrite legacy unversioned scenes (default: all in `Assets/Scenes`) as FoxLevel version 2 |

Gameplay loop: edit the script → `FoxProject check` → `FoxProject test` → run FoxPlayer or editor Play mode, whose Console evaluates Lua in the running game.

### project.json and Publishing
- Keys: `name`, `startupScene`, `scenes` (published scenes; empty = every scene in `Assets/Scenes`), `autoload` (script paths, or `{ "script": path, "properties": { name: value } }` to override the script's property defaults; instantiated in order; `FoxProject check` validates the overrides), `input` (action → key names), `window` (`title`, `width`, `height`, `fullscreen`), `graphics` (project-wide rendering settings, below). Comments are allowed. Unknown keys, bad key names and missing files are errors; FoxPlayer refuses to start on them.
- `FoxProject publish` writes the selected project's `out/Publish/<ProjectName>/`, incrementally unless `--clean`: FoxPlayer from FoxProject's own build configuration as `<ProjectName>.exe` with its DLLs, engine-owned `Engine/Shaders` and `Engine/Scripts` without `types/`, non-test game scripts, the listed scenes plus scenes named by `scene` script properties or script literals, their cooked meshes (`Cache/Meshes`), textures and particle presets, and `project.json` marked `"published": true` (no hot reload, no frame stats in the title). Output cannot overlap project assets/cache or engine sources.
- `graphics` (`GraphicsSettings`, `Engine/Core/GraphicsSettings.h`): project-wide `shadows` (`distance`, `contactShadows`), `toneMapping`, `bloom`, `motionBlur`, `ambientOcclusion` (`technique`, `ssao`, `gtao`) and `antiAliasing` (`method` `off`/`fsr`/`taa`, `fsr`, `taa`, `fxaa`); every key is optional and falls back to the engine default. Levels no longer carry these (a level's own copy only warns); colour grading and fog stay per level. FoxPlayer and the editor set `SceneRuntime::graphics` from it before the first scene load and every load re-applies it (`ApplyGraphicsSettings`), replacing what scripts changed through `fox.graphics`. The editor edits it in `Edit > Project Settings` and saves only the `graphics` member (`Project::SaveGraphics`, comments and formatting elsewhere kept).
- Every published scene must load: a scene mesh with neither a source nor a cooked entry aborts the publish. `scenes` lists the scenes whose assets are in the repository (`Assets/Sponza/` is not).
- Distribute a Release publish: a Debug player opens a log console and needs the Visual Studio debug runtimes (publish warns). Target machines need the Microsoft Visual C++ x64 redistributable.

## Coding Conventions

- **Naming**: Types/public functions `PascalCase`, locals/private `camelCase`, members `m_` prefix, constants `k_` prefix
- **Error handling**: `SE_HR(expr)` for HRESULT — logs + debug break. No exceptions.
- **COM pointers**: Always `ComPtr<T>`. Never raw `Release()`.
- **No singletons**: Subsystems owned by top-level `Engine` class, passed by reference.
- **Comments**: Only when the *why* is non-obvious.
- **HLSL**: One file per shader. Entry points: `VS_Main` / `PS_Main` / `CS_Main`.
- **Headers**: Public at `Engine/include/Engine/<Subsystem>/Name.h`, impl at `Engine/src/<Subsystem>/Name.cpp`.
- **Lua**: `snake_case` functions, fields and script properties; `PascalCase` script classes and their files (`Assets/Scripts/Game/PlayerController.lua`); one class per file, returned from the module; tests in `<Name>_test.lua` beside it.
- **Boundary**: Engine never includes Player, Editor or Tools headers; they include only `<Engine/...>`. Lua and sol2 stay inside `Engine/src/Scripting/`.

## Working Rules

1. **One milestone at a time.** Compile, run in test scene, commit before starting next.
2. **Test project is canonical.** `Projects/Showcase/project.json` + its `Assets/Scenes/showcase.json`, run by FoxPlayer and editor Play mode, are the live integration target. Wire everything into it; gameplay belongs in Lua scripts, not in `Player/`.
3. **No premature abstraction.** Refactor only when duplication actually hurts (3+ occurrences).
4. **Commit format**: Follow Conventional Commits v1.0.0 (e.g., `feat(renderer): add GTAO pass`).
5. **Dependencies are additive.** Add via vcpkg or `ThirdParty/`. Never inline library source.
6. **Platform**: Windows 10+ x64 only. No cross-platform layers.
7. **Debug-first**: Default config is Debug. RelWithDebInfo for profiling.

## Design Decisions

### Forward-Only Rendering
No deferred pass. All geometry in a single HDR forward pass into `m_forwardHDR_RT` (R16G16B16A16_FLOAT). MRT output: RT0 = HDR color, RT1 = view-space normal (xyz) + direct-sun luminance fraction (w, for `ContactShadows`), RT2 = UV velocity (for TAA/FSR/MotionBlur).

### PBR / IBL
- Cook-Torrance BRDF: GGX NDF, Smith-Schlick geometry, Schlick Fresnel
- IBL from equirectangular panorama: cosine-weighted irradiance, GGX-prefiltered specular, and BRDF LUT
- One authored horizontal planar reflector can supplement IBL without screen-space reflection artifacts
- Reflection probes (`settings.reflectionProbes`: `[{ "position": [x,y,z], "extents": [hx,hy,hz], "blendDistance": 5 }]`, first 8 used): captured once after a level loads (sun CSM refit per face, current point/spot shadows, global IBL only, no probe recursion) and blended in `IBL()` specular by `saturate(distance inside the box / blendDistance)`, the remainder from the global map; diffuse irradiance stays global and the planar reflector still overrides on its plane
- Panorama loaded as R16G16B16A16_FLOAT and filtered on the GPU during level preparation

### Depth Buffer
Created as `R32_TYPELESS` with DSV view (`D32_FLOAT`) and SRV view (`R32_FLOAT`) for post-process reads.

### Alpha Handling
- `AlphaCutoff > 0` in MaterialCB triggers `clip()` in PS (hard-edge cutout)
- `AlphaMode::Transparent` enables src-alpha blend + no-cull raster
- Auto-detected from glTF metadata or Assimp opacity texture; scene JSON `alphaCutoff` override

### Post-Process SRV/RTV Hazard Prevention
When a pass needs to both read and write the same RT (e.g. GTAO apply), use a multiply blend state to avoid binding the same texture as both SRV and RTV simultaneously.

### GPU Particle System
- **Compute shaders** for emit/update/reset — fully GPU-driven, no CPU readback
- **Structured buffers**: particle pool (80 bytes), instance output (64 bytes, includes velocity), dead list, counters
- **Indirect draw** — GPU writes draw args, CPU never reads alive count
- **Flipbook atlas** — configurable columns/rows/frameCount/speed for animated sprites
- **Two shader modes**: 0 = textured billboard (flipbook), 1 = ember glow (procedural)
- **Per-emitter blend**: additive (fire/embers) or alpha blend (smoke)
- **Billboard controls**: fixed angle, optional random rotation, and per-emitter UV texture rotation
- **Tracer support**: velocity-aligned stretch for bullet/trail effects
- **Preset defaults**: load emitter presets from JSON (`Assets/Particles/Presets/`)
- **Soft particles**: depth-fade near geometry intersections
- **HDR colors**: values > 1.0 trigger bloom glow

### Development Asset Loading
- Levels and source assets are loaded directly during the current runtime/rendering phase.
- `LevelLoadOperation` prepares dependencies asynchronously, uploads GPU resources on the main thread, and reuses the in-memory `AssetManager` cache.
- glTF (`.gltf`/`.glb`) is read natively with cgltf (`Renderer/GltfImport.cpp`; MikkTSpace tangents when the file has none; Draco/meshopt compression is rejected); Assimp imports FBX, OBJ and everything else. `Mesh::Import` takes an optional `MeshImporter` to force either path; both produce the same left-handed output (Z mirrored, node transforms baked, one submesh per primitive instance in mesh order). `MeshCache` cooks imported meshes to `Cache/Meshes/*.fxmesh` (zstd, 256 KiB blocks) on first load or via `FoxCook` (`Tools/FoxCook`).
- Cooked entries invalidate when the source or any side file the importer read (`.bin`, `.mtl`, `.foxmat`, ...) changes, when the importer (cgltf or Assimp) or its version changes, or when `k_meshCacheVersion` is bumped; a missing source loads its cooked entry.
- Layered terrain: a glTF material whose `extras.fox.material` names a `.foxmat` sidecar (JSON, path relative to the glTF; `format` `"FoxMaterial"`, `version` 1, `type` `"terrain"`, 1–4 `layers` of `albedo`/optional `normal`/`worldScale`, `albedoAlphaIsRoughness`, `splat {texture, uvSet, uvScale}`, optional `overlay {texture, uvSet, uvScale, strength}`, `roughnessScale`; `uvScale` is an optional `[sx, sy]`; texture paths relative to the sidecar) becomes `MaterialKind::Terrain`. Layers tile world X/Z × `worldScale` and are drawn by `Basic.hlsl` compiled with `FOX_TERRAIN=1`; an invalid sidecar logs `foxmat '<path>': <reason>` and keeps the glTF's own material.
- World-planar slots & detail neutral: glTF `extras.fox.worldUV` maps named texture slots to UV set 3 (world X/Z × scale, zero offset; normal maps on world UVs use a world-aligned tangent frame), and `extras.fox.detailAlbedo.neutral` sets the linear neutral value for overlay blending (default `0.2176376`).
- Billboards: glTF `extras.fox.billboard: "cylindrical"` marks a material whose primitives carry a `_BILLBOARD` VEC2 attribute (side, up offset in metres; `POSITION` is the card's base point); the cgltf path stores it in UV set 2 (unavailable to that material's slots, which fall back to set 0), grows the bounds to every facing, and `Basic.hlsl`/the shadow shaders turn the card about +Y toward the camera or light. Without `_BILLBOARD` the primitive loads as an ordinary mesh with a warning.
- Textures still use offline BC DDS from `Tools/ConvertTextures.ps1`.

## Current Milestone Roadmap

### Completed (Phase 1–9 partial)
M01–M55: Foundation, renderer bootstrap, input, lighting, scene, physics, advanced rendering (PBR, IBL, shadows, bloom, HDR, SSAO, alpha blending; the original SSR experiment was retired)
M56: Spot lights (cone angle, inner/outer falloff, shadow map)
M57: Cascaded Shadow Maps (4-cascade)
M58: Emissive materials
M59: FXAA
M60: Volumetric fog / god rays
M67: GPU compute particle system
M68: Per-emitter blend mode, drag, flipbook fire, ember shader
M69: Smoke particles with expanding billboard puffs
M70: More particle effects (explosions, sparks/trails, dust)
M71: Particle asset serialization / default presets
M72: Material workflow correctness (metallic/roughness, packed MR, specular/glossiness; node-transform baking at import)
M62: TAA (jittered projection, per-object motion vectors, variance-clipped resolve) + geometric specular AA
M63: FSR 3.1 upscaling (vendored prebuilt DX11 SDK in `ThirdParty/fsr3/`; upscale-only — frame generation needs DX12/Vulkan; Native AA mode is the default AA path, mutually exclusive with TAA)
M73: Lua scripting (script components + autoloads, lifecycle, coroutines, hot reload; editor Play mode, Console and script properties; generic FoxPlayer; FoxProject CLI with tests, validation and publish)
M74: Actors (`fox.actor` classes from mesh/light/emitter/collider components, per-placement overrides, `fox.world` spawning, kinematic bodies; editor placement and editing)
M75: Vehicles (Jolt chassis + suspension/tire/drivetrain simulation, async runtime spawn, `fox.vehicle` scripting, chase-camera demo scene, publish support)
M76: Tracks (LMU track importer, Road Atlanta level on static mesh colliders, collider-only level meshes)
M61: Decals (projected box decals: level `decal` entities, `fox.decal` runtime spawns, editor support; glTF mesh decals `extras.fox.decal`; LMU road lines, details and skid marks import as mesh decals)
M77: Surfaces and contact fidelity (per-triangle surfaces from the `.tdf`, unsprung wheel mass and tire spring, interpolated contact grid with procedural bumps, surface grip/resistance/sink, queued vehicle spawns)
M78: Track corridor (FoxTrack from the AIW or road blocks, (s, lateral) projection, surface-probed legal/kerb/drivable/wall edges, corner classification, pit lane, `fox.track`, editor overlay)
M79: Car envelope and racing lines (envelope measured on the car's own physics, per-car kerb classes, optimal/geometric/tight lines with speed profiles, cached in `Cache/AI`, `fox.track.racing_lines`, overlay)

### Next Up

- M80–M83: AI drivers (hotlap driver, personalities and mistakes, traffic avoidance, racecraft)

### Deferred
- Phase 10: Animation (implement when needed)
- Phase 11: Engine tooling & profiling
- Phase 13: Editor
