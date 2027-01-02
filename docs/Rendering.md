# Rendering

A forward renderer in HDR, without a deferred pass. Settings live in `project.json` under `graphics` (`GraphicsSettings.h` lists every key and default); colour grading, fog and reflection probes belong to the level.

## The frame

`SceneRuntime::Render`, then `PostProcess`:

1. Sky and environment maps, reflection probe captures, sun and local shadow maps
2. Ray scene and global illumination probes, when ray tracing needs them
3. Planar reflection and vehicle mirrors
4. **Prepass**: sky and mirrors; depth, normal, roughness and velocity of opaque and cutout surfaces (`FOX_PREPASS`)
5. Contact shadows, ambient occlusion and ray-traced reflections, computed from the prepass
6. **Lit pass** (`FOX_PREPASSED`): opaque surfaces with depth test `EQUAL`, then blended ones, then particles
7. Fog → FSR or TAA → motion blur → exposure metering → bloom → tone mapping → FXAA → UI

- `EQUAL` works because `SpirvCompiler` marks every `SV_Position` `Invariant`.
- Probes, mirrors, the planar reflection and unlit views use a single pass (`Stage::Full`) without screen-space effects.
- Blended surfaces draw last: call `SubmitMeshInstances` or `DrawQueued` after every other opaque shape.
- Targets: HDR colour (RGBA16F), view-space normal + roughness, UV velocity, `D32_FLOAT` depth.
- To read and write one target, use a multiply blend state instead of binding it as a texture.

**Culling and batching.** `ForwardPipeline::SubmitMesh` culls the mesh, then each submesh: against the frustum, and in the main view against what hid it a few frames ago (`OcclusionCuller`). `Flush` instances submeshes submitted more than once with one material and sorts the rest: opaque front to back, blended back to front. A submesh with placements of its own is one instanced draw of those in view. Mesh parts are ranges of large shared buffers (`GeometryPool`), so neighbours merge into one indirect draw.

## Classes

| Class | Job |
|---|---|
| `Renderer` | Owns the RHI device and swap chain |
| `ForwardPipeline` | Material shading, tables and render queue |
| `CascadedShadowMap` | Four stabilised sun cascades. Level meshes are cached: moving the camera draws only the uncovered strips, moving casters go on top every frame |
| `FarSunShadow` | Two cached maps of the level's meshes past the cascades, for levels with `settings.farSunShadow`; redrawn a tile per frame, so they lag a fast sun |
| `OcclusionCuller` | Reads back a reduced depth buffer and tests boxes on the CPU, one to three frames late; what moves hides nothing (`fox.graphics.occlusion_culling`) |
| `CabinOcclusion`, `DriverRig` | A car's interior light and driver's arms |
| `LocalShadowAtlas` | 2048² atlas for 8 point and 8 spot lights, caching static tiles |
| `ShadowBatcher` | Instanced shadow draws: opaque without a pixel shader, then cutouts and billboards |
| `ContactShadows` | Short screen-space sun shadows; darkens sunlight only |
| `EnvironmentLighting` | Irradiance, specular IBL and BRDF LUT from the panorama or procedural sky |
| `ReflectionProbes` | Up to 8 box-projected probes, captured at load and when the sun moves 5° |
| `SSAO`, `GTAO`, `RTAO` | Ambient occlusion; applied to ambient light only |
| `RayReflections`, `GlobalIllumination` | Ray-traced reflections and indirect light |
| `PrepassRays`, `Denoiser` | What RTAO and reflections share; NRD's REBLUR behind it |
| `ToneMap` | Auto-exposure, tone curve, grading |
| `ParticleSystem` | GPU simulation and indirect draws |
| `UiRenderer` | The game UI, see [UI.md](UI.md) |
| `RenderTarget`, `Fullscreen` | State-tracking targets; full-screen passes |
| `Rhi::GpuScope` | RenderDoc marker + GPU timing, shown in the editor's statistics |

## RHI

`Rhi.h` is explicit: pipelines, barriers, and bindings per pass and per draw. Slots nobody binds read as zero.

- Slang compiles HLSL to SPIR-V. The result and the driver's pipelines are cached in `Cache/Shaders`, keyed by source contents. Raise `k_cacheVersion` in `SpirvCompiler.cpp` when compile options change.
- Debug builds enable the validation layer with synchronization checks; captures and `RhiTests` fail on any message.
- `ShaderSpirvTests` compiles every permutation and checks bindings and buffer packing.
- `RenderGraph` derives barriers from the states passes declare. It is tested, but the frame does not use it yet.
- `Device::Memory` splits graphics memory into textures, targets, geometry, ray tracing and uploads, plus `unused` (held by the allocator without a resource) and `foreign` (FSR, frame generation, the driver). `MemoryUses` lists it by resource name; a texture's name is its file. The editor's statistics show the split, captures both.
- `FoxPlayer --gpu-memory <MB>` runs as on a card with that much memory. Without memory, a resource is missing from the picture or a level load fails; neither may crash.
- Two levels are never in graphics memory at once: the active one gives up its assets when the next has been read, before its uploads start (`SceneRuntime::ReleaseLevelAssets`).
- Camera depth is reversed, 1 at the near plane and 0 at the far one, in a float buffer: surfaces 2 cm apart stay apart to the far plane. Compare with `Greater`, clear to 0, treat 0 as sky. The sun's shadow maps use ordinary depth.
- Texture files with the same content share one texture (`AssetManager::UploadTexture`), so a repeated map costs memory once.

## Ray tracing

`graphics.rayTracing` holds a master switch, `enabled`, and one switch per effect. Lua has the same four on `fox.graphics`; they last until the next scene load.

| Effect | Switch | Tuning | Without it |
|---|---|---|---|
| RTAO | `ambientOcclusion` | `ambientOcclusion.rtao` | GTAO or SSAO (`ambientOcclusion.technique`) |
| Reflections | `reflections` | `reflections` | Probes and the planar reflector |
| Global illumination | `globalIllumination` | `globalIllumination.probeSpacing` | Irradiance maps and probes |

RTAO also needs `ambientOcclusion.enabled`. RTAO and reflections need NRD.

- **Ray scene** (`RayScene`): opaque and cutout submeshes with their materials; billboards are two crossed cards. `CommandList::BuildRayScene` must run in every frame that traces. In `RayScene.hlsli`, texture indices need `NonUniformResourceIndex`.
- **RTAO**: cosine-distributed rays with a 4-frame history; a longer one leaves a passing car's shade on the wall. Foliage makes it expensive (3 ms at 720p in Bistro), so GTAO is the default.
- **Reflections**: one GGX ray per pixel on opaque surfaces smoother than `maxRoughness`; clearcoat rays follow the coat. NRD cannot rescale its history, so its input keeps one exposure (`RayReflectionExposure`) and restarts after 5 stops of drift.
- **Global illumination** (DDGI): four nested 16×8×16 probe grids around the camera, spacing doubling per grid. One grid updates per frame, with 128 rays per probe.
- `halfRate` traces every other pixel; the denoiser fills in the rest.

**Checking them.** The editor's Show menu has *Ray Tracing Scene* (red or yellow where rays and raster disagree) and *Path Traced Reference* (`PathTracer`), which ray-traced effects are judged by. Turn anti-aliasing off to compare.

## Exposure

The tone mapper meters a luminance histogram in EV100 and adapts between `minEV100` and `maxEV100`.

- Light units: a sun intensity of 2.6 equals 100,000 lux (`ToneMap::k_nitsPerUnit`).
- Metering uses the 50th–95th percentile and mostly ignores geometry within about 1.2 m, such as a cockpit.
- `exposure` is a bias, or the fixed exposure with `autoExposure: false`. `exposureCurve` (`[[ev100, ev], ...]`, at most 8 points) replaces the built-in compensation that keeps nights dark.

**Pre-exposure.** Every shader that writes HDR multiplies by this frame's pre-exposure, so night radiance fits half floats; the tone mapper divides it out. History buffers rescale by the change. The sky and IBL maps keep their own storage scale, probes the exposure of their capture. Emissive surfaces, unlit particles and the sun disc use `ToneMap::SelfLitScale`, so lamps still look like lamps on a dark frame.

## Anti-aliasing and FSR

FSR (native resolution by default) and TAA exclude each other; FXAA is separate.

- **Windows** uses AMD's signed libraries: FSR 4 where the GPU supports it, else 3.1. `antiAliasing.fsr.machineLearning: false` always picks 3.1, at about a quarter of the GPU time. **Linux** builds 3.1 from source.
- **Frame generation** (`frameGeneration`, Windows player only): AMD's swap chain presents from its own threads, so call `VulkanDevice::WaitIdle`, never `vkDeviceWaitIdle`. It needs four queues in the graphics family. The UI is not interpolated.

## Shaders

Shared includes: `Frame.hlsli` (per-frame constants), `Material.hlsli` (tables, `EvaluateSurface`), `Brdf.hlsli`, `Lights.hlsli`, `Environment.hlsli` (IBL, probes, planar), `Decals.hlsli`, `HitShading.hlsli` (what a ray hits). A shader without derivatives defines `SAMPLE_MATERIAL` before the first include.

**Constant buffers** (`Basic.hlsl`)

| Slot | Contents |
|---|---|
| b0 | View matrices, current and previous |
| b1 | Sun, camera position, IBL intensity |
| b2, b5 | Point lights; spot lights |
| b4 | Frame index, pre-exposure, IBL storage scale, reflection limit and exposure, time |
| b6 | Shadow cascades |
| b7 | Planar reflection |
| b8 | Far sun shadow (also in the fog pass) |
| b9 | Reflection probes |
| b10 | Global illumination grids |
| b11 | Cabin of the car in view |

**Textures and buffers**

| Slot | Contents |
|---|---|
| t3 | Sun shadow cascades |
| t4, t10, t11 | Irradiance, specular environment, BRDF LUT |
| t5, t6 | Local shadow atlas and its tiles |
| t8, t28 | Reflection probes: irradiance, specular |
| t12 | Planar reflection |
| t13, t14 | Ambient visibility; contact shadow |
| t15, t16 | Ray-traced reflections and the view depth they belong to |
| t17–t19 | GI probes: irradiance, distance moments, offset and age |
| t20 | Cabin distance field, a layer per depth slice |
| t21, t22 | Far sun shadow: near, whole level |
| t29, t33 | Instance table (vertex shader); material table |
| t30–t32 | Decals: data, albedo, normal |

**Samplers**: s0 materials, s1 cascades, s2 local shadows, s3 decals, s4 equirectangular maps, s5 clamp (BRDF LUT, planar).

**Material textures** have no registers: the material table stores indices into one bindless array (`g_textures`, set 1), read with `MAT_TEXTURE(TEX_*)`. Slang needs both `[[vk::binding(0, 1)]]` and `register(t0, space1)` to put an array in set 1, and it drops `precise`.

## Captures

`FoxPlayer --capture <spec.json> [--capture-out <dir>]` renders fixed views offscreen, without a window or display server, and writes a PNG, an HDR DDS, GPU timings and graphics memory (`capture.json`). `Player/src/CaptureSession.h` documents the spec. Ray-traced effects are on only where the spec asks for them, whatever the project uses; its other settings do apply. `FoxProject compare <reference> <captured>` compares two folders with FLIP.

| Test | Runs on | References |
|---|---|---|
| `RenderParity` | Windows, your GPU | `Projects/Showcase/Cache/Goldens/vulkan`, local only |
| `RenderParitySector4` | the same; needs its cars and tracks | `Projects/Sector4/Cache/Goldens/vulkan`, local only |
| `RenderLavapipe` | Linux, Mesa's CPU driver | `Tests/Captures/lavapipe` |
| `RenderNoRayTracing` | the same, as a device without ray tracing | `Tests/Captures/no_ray_tracing` |

Record the references of both parity tests before a renderer change, from the same build configuration and GPU:

```powershell
FoxPlayer --capture Tests/Captures/parity.json --capture-out Projects/Showcase/Cache/Goldens/vulkan
FoxPlayer --project Projects/Sector4 --capture Projects/Sector4/Tests/Captures/parity.json --capture-out Projects/Sector4/Cache/Goldens/vulkan
```

After an intended change, record the Linux ones too, with `VK_LOADER_DRIVERS_SELECT="*lvp*"`; commit only the PNGs and `capture.json`. Captures use FSR 3.1 whatever the project says, because FSR 4 keeps state between runs.
