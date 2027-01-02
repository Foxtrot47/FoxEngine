# Vehicles

Cars are run-time objects, not level entities: `fox.vehicle.spawn(path, position, yaw)` queues one and returns a handle to drive once `ready` is true. Spawns load in order, so a grid of one car imports its meshes once. Spawn opponents with `reduced_textures`: their textures stay at 1024 pixels or less until `listener_view` makes the car the focused one, which then reads the full files. The next scene load removes every car. In `Projects/Sector4`, `Assets/Scripts/Actors/CarSpawn.lua` is the reference for input, `Actors/CarCamera.lua` for cameras.

`fox.vehicle.definitions()` lists the installed cars. Sector4's meshes and sounds are proprietary; [its importers](../Projects/Sector4/docs/Importing.md) make a car's directory from source files.

## vehicle.json

Vehicle space is +X right, +Y up, +Z forward, in metres.

| Key | Contents |
|---|---|
| `chassis`, `front`, `rear`, `engine`, `gearbox`, `differential` | Physics, from the car's data |
| `layout` | File with wheel positions and the collision hull |
| `tires`, `aero` | Slip-curve tire and ride-height/rake/yaw aero map |
| `visual` | Body, four `wheels`, optional `spindles` (steer, do not spin), `steeringWheel`, `driver` and `cockpit` |
| `cameras` | Eye points `driver` and `bumper`: `[x, y, z]` or `{ "position", "pitch", "fov" }`; read with `car:camera_mount(name)` |
| `mirrors` | Flat working mirrors |
| `headlights`, `taillights` | Spot lights that follow the chassis |
| `lamps` | Up to 4 emissive meshes: `role` is `head`, `tail` or `brake` |
| `audio` | See Sound |
| `game` | Object for the game: its C++ module, and its scripts through `fox.vehicle.info(path).game`. Sector4 keeps the racing class and the live dash there |

- **Mirrors**: `position`, `normal` (towards the driver), `size`, `resolution`, optional `outline` (the glass's shape), `aim` (the plane reflected on, when adjusted away from the glass) and `hideCar` (for a camera's screen). Each is a scene render, so they work only from the driver's eye and while in view.
- **Lights**: irradiance has no inverse-square term, so headlight intensities are tiny (about 0.01) while `volumetricIntensity` is large (60). All spot lights in a scene share a limit of 8, and only the first lights the fog. `fox.Vehicle.headlights` switches the set.
- **Cockpit**: `visual.cockpit.mesh` is drawn only from the driver's eye and loads when the car is first focused; every other camera sees `outside`. `always` draws `mesh` for both. `occlusion` is a distance field of the cabin with open windows, so the interior reflects the sky only through them.
- **Driver**: `visual.driver` has a `mesh` and a `rig` that poses the arms on the wheel.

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

To compare with the original, render a recorded drive with `FoxProject audio-render`; Sector4's importers hold the recording and comparison scripts.
