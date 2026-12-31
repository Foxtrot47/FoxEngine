# Vehicles and tracks

Cars are run-time objects, not level entities: `fox.vehicle.spawn(path, position, yaw)` queues one and returns a handle to drive once `ready` is true. Spawns load in order, so a grid of one car imports its meshes once. The next scene load removes every car. `Assets/Scripts/Actors/CarSpawn.lua` is the reference for input, `Actors/CarCamera.lua` for cameras.

`fox.vehicle.definitions()` lists the installed cars. Their meshes and sounds are proprietary.

## vehicle.json

Vehicle space is +X right, +Y up, +Z forward, in metres.

| Key | Contents |
|---|---|
| `chassis`, `front`, `rear`, `engine`, `gearbox`, `differential` | Physics, from the car's data |
| `layout` | File with wheel positions and the collision hull |
| `tires`, `aero` | Slip-curve tire and ride-height/rake/yaw aero map |
| `visual` | Body, four `wheels`, optional `spindles` (steer, do not spin), `steeringWheel`, `driver`, `cockpit` and `dash` |
| `cameras` | Eye points `driver` and `bumper`: `[x, y, z]` or `{ "position", "pitch", "fov" }`; read with `car:camera_mount(name)` |
| `mirrors` | Flat working mirrors |
| `headlights`, `taillights` | Spot lights that follow the chassis |
| `lamps` | Up to 4 emissive meshes: `role` is `head`, `tail` or `brake` |
| `audio` | See Sound |

- **Mirrors**: `position`, `normal` (towards the driver), `size`, `resolution`, optional `outline` (the glass's shape), `aim` (the plane reflected on, when adjusted away from the glass) and `hideCar` (for a camera's screen). Each is a scene render, so they work only from the driver's eye and while in view.
- **Lights**: irradiance has no inverse-square term, so headlight intensities are tiny (about 0.01) while `volumetricIntensity` is large (60). All spot lights in a scene share a limit of 8, and only the first lights the fog. `fox.Vehicle.headlights` switches the set.
- **Cockpit**: `visual.cockpit.mesh` is drawn only from the driver's eye and loads when the car is first focused; every other camera sees `outside`. `always` draws `mesh` for both. `occlusion` is a distance field of the cabin with open windows, so the interior reflects the sky only through them.
- **Driver**: `visual.driver` has a `mesh` and a `rig` that poses the arms on the wheel.
- **Dash**: `visual.dash` names a FoxDash file of texts and bars. `VehicleDash` draws them into the texture that materials with the emissive texture `dash_readout.dds` show. What the simulation lacks (temperatures, fuel) keeps its default text.

## Physics

Each wheel is an unsprung mass on a radial tire spring, and reads the ground through a grid of contact points, so kerbs and bumps reach it as it rolls. Its surface sets grip, bumps, drag and how far it sinks (Surfaces in [Assets.md](Assets.md)).

- **Drafting**: the strongest wake of a car ahead reduces drag and downforce; `fox.Vehicle.wake` is 0..1. The amounts are tuned, not measured.
- **Steering assist**: `set_input(..., assisted)` keeps keys and thumbsticks from overloading the front tires, and countersteers slides. A steering wheel sets the lock itself.
- **Not modelled**: tire temperature, pressure and wear, wet grip, aligning torque.

`VehicleTests` checks the Porsche against real figures.

## Sound

`"audio": { "sound", "environment", "roadCar", "transmissionGain", "transmissionOutsideGain" }`; only `sound` is required.

- `sound` is the car's FoxSound file. `environment` is a project file whose tire, surface, wind and brake events replace the car's of the same name.
- FMOD plays it. Without FMOD, a sound device or the files, the car is silent.
- `fox.Vehicle.listener_view` (`cockpit`, `bonnet`, `bumper`, `chase`, `trackside`, `free`) says who listens, and focuses the car. The first three play its inside sounds; every other view and car plays the outside ones.
- The transmission is louder than recorded, as in real race cars. `roadCar` turns that off.

**FoxSound** has `inside` and `outside` event trees. Nodes are `multi`, `random`, `switch` and `crossfade`; leaves are `loop` and `burst` with a `sample`. `volume` and `pitch` multiply down the tree, each a number or a curve over an input such as `engineRpm`. `Engine/Audio/SoundTree.h` lists every input and key; unknown ones are errors. A **FoxSoundSet** adjusts another file: view and event volumes, pitches and replacement samples.

To compare with the original, record it with its telemetry (`capture_*_audio.py`), render the same drive with `FoxProject audio-render`, then run `compare_ac_audio.py` or `compare_vehicle_audio.py`.

## Importing cars

The importers in `Tools/External/` turn extracted source files into a car's directory. Run one with `--help` for its inputs. Build `FoxCook` first: it compresses the textures.

- `LMU/import_lmu_all.py` imports every car the project uses; `import_lmu_car.py` one. They read a setup file for springs, wings and fuel, and write `vehicle.json` too.
- Cars in its `HAND_TUNED` table keep their `vehicle.json`: only meshes and sounds are refreshed.
- `AC/`: `import_ac_vehicle.py`, `export_ac_physics.py`, then `import_ac_audio.py`, which needs the FMOD Studio SDK.
- The source's aero coefficients are per ρv², ours per ½ρv²: `export_lmu_physics.py` doubles them.

## Tracks

`LMU/import_lmu_track.py` and `F1/import_f1_track.py` write a track, its scene, its surface table and its AI corridor ([Racing.md](Racing.md)). Geometry is split into 250 m cells by kind:

| Meshes | Contents |
|---|---|
| `surface_*` | Asphalt, kerbs, grass and gravel; these collide |
| `ground_*` | Terrain, painted lines and skid marks (mesh decals) |
| `scenery_*` | Shadow casters |
| `*_props` | Models placed more than once, stored once for the whole track |
| `*_wide` | Meshes over 1 km across, kept whole |
| `collision.gltf` | Invisible walls and barriers; for F1 tracks the ground cars drive on |

Grass becomes a terrain material and trees become billboards. Puddles, marshals, birds and timing triggers are left out. `F1/zandvoort_plus.py` rebuilds part of a track before it is baked: use its approach instead of editing the baked files.

**The files are proprietary**, so they are not in the repository: `python Tools/content.py pull` downloads them (see Content storage in [Assets.md](Assets.md)). JSON files stay in Git, so physics tests and `check` pass without them, but there are no cars or tracks to see and `publish` fails. After an import, push the pack.
