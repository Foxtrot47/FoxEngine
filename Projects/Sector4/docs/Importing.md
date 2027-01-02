# Importing cars and tracks

The formats are described in [Vehicles.md](../../../docs/Vehicles.md) and [Assets.md](../../../docs/Assets.md).

## Importing cars

The importers in `Projects/Sector4/Tools/External/` turn extracted source files into a car's directory. Run one with `--help` for its inputs. Build `FoxCook` first: it compresses the textures.

- `LMU/import_lmu_all.py` imports every car the project uses; `import_lmu_car.py` one. They read a setup file for springs, wings and fuel, and write `vehicle.json` too.
- A new car needs its racing class: `--class gt3`, one of `Cars.CLASSES` in `Game/Cars.lua`. Importing it again keeps the class.
- Cars in its `HAND_TUNED` table keep their `vehicle.json`: only meshes and sounds are refreshed.
- `AC/`: `import_ac_vehicle.py`, `export_ac_physics.py`, then `import_ac_audio.py`, which needs the FMOD Studio SDK.
- To compare a car's sound with the original, record it with its telemetry (`capture_*_audio.py`), render the same drive with `FoxProject audio-render`, then run `compare_ac_audio.py` or `compare_vehicle_audio.py`.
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

**The files are proprietary**, so they are not in the repository: `python Tools/content.py --project Projects/Sector4 pull` downloads them (see Content storage in [Assets.md](../../../docs/Assets.md)). JSON files stay in Git, so physics tests and `check` pass without them, but there are no cars or tracks to see and `publish` fails. After an import, push the pack.
