# Vehicles and tracks

Cars are run-time objects, not level entities: `fox.vehicle.spawn(path, position, yaw)` loads one asynchronously and returns a handle to drive once `ready` is true. The next scene load removes every car. `Assets/Scripts/Actors/CarSpawn.lua` is the reference: input, cameras and HUD.

Two cars are set up: the Porsche 911 GT3 R (default) and the Ferrari 488 GTE Evo. Their meshes and sounds are proprietary.

## vehicle.json

Vehicle space is +X right, +Y up, +Z forward, in metres.

| Key | Contents |
|---|---|
| `chassis`, `front`, `rear`, `engine`, `gearbox`, `differential` | Physics, written by hand from the car's data |
| `layout` | File with wheel positions and the collision hull |
| `tires`, `aero` | Slip-curve tire and ride-height/rake/yaw aero map |
| `visual` | Body, four `wheels`, optional `spindles` (steer, do not spin) and `steeringWheel` |
| `cameras` | Named eye positions (`driver`, `bumper`); read with `car:camera_mount(name)` |
| `mirrors` | Flat working mirrors |
| `headlights`, `taillights` | Spot lights that follow the chassis |
| `lamps` | Up to 4 emissive meshes: `role` is `head`, `tail` or `brake` |
| `audio` | Sound definition |

- **Mirrors**: `position`, `normal` (towards the driver), `size`, `resolution`, optional `outline` (the glass's shape) and `aim` (the plane reflected on, when adjusted away from the glass). Each costs a scene render while the camera is within 3 m and looking at it.
- **Lights**: irradiance has no inverse-square term, so headlight intensities are tiny (about 0.01) while `volumetricIntensity` is large (60). All spot lights in a scene share a limit of 8, and only the first lights the fog. `fox.Vehicle.headlights` switches the set.
- **Not modelled**: tire temperature, pressure and wear, wet grip, aligning torque, grip per surface, drafting.

`VehicleTests` checks the Porsche against real figures.

## Sound

FMOD plays a car's `audio.json`; without it, or without the sound files, the car is silent.

- There are two banks. `outside` is placed in 3D; `inside` plays head-locked while a script sets `fox.Vehicle.onboard_sound`.
- Loops (`engine`, `transmission`, `tires`) follow curves over rpm, throttle, speed, torque or tire slip. `starter`, `shiftUp` and `shiftDown` are one-shots, each a list of random choices.
- Distance is plain 1/d. There is no reverb.
- Layered loops exceed full scale, so the output limiter works hard.

To compare with the original, record its output (`record_loopback.py`), render the same rpm sweep offline (`render_vehicle_audio.py`), then run `compare_vehicle_audio.py` on the two. `--track-rpm` recovers the rpm from a recording.

## Importing

The importers in `Tools/External/` turn extracted source files into a car's meshes, textures, `layout.json`, `tires.json`, `aero.json` and `Audio/`, or into a track and its scene. Run one with `--help` for its inputs. Build `FoxCook` first: it compresses the textures.

- Paste only the glass from the mirror fitter's output: it lists displays too.
- Shared files are passed with `--shared`; without them, parked cars and tents are grey.
- The source's aero coefficients are per ρv², ours per ½ρv²: the exporter doubles them.
- The Porsche's sound was exported with `--loop-gain inside:992_GT3R_in_idle.wav:10` and `--loop-gain outside:GT3_EXT_SKID_HARD.WAV:14`, tuned against recordings and by ear.

## Tracks

Road Atlanta and Daytona are imported levels. Geometry is split into 250 m cells by kind:

| Meshes | Contents |
|---|---|
| `surface_*` | Asphalt, kerbs, grass and gravel; these collide |
| `ground_*` | Terrain, painted lines and skid marks (mesh decals) |
| `scenery_*` | Shadow casters |
| `*_wide` | Meshes over 1 km across, kept whole |
| `collision.gltf` | Invisible walls and barriers |

Grass becomes a terrain material and trees become billboards. Puddles, marshals, birds and timing triggers are left out.

**The files are proprietary**, so they are not in the repository: `python Tools/content.py pull` downloads them (see Content storage in [Assets.md](Assets.md)). A clone without them passes `check` and the tests, but shows no cars or tracks, and `publish` fails. After an import, push the pack.
