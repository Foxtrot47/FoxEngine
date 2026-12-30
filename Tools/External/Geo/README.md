# Nice, France Geospatial World Pipeline (`Tools/External/Geo/`)

Reproducible pipeline that fuses **Google Photorealistic 3D Tiles** with **IGN France LiDAR HD** (15+ pts/m² classified COPC point clouds, 0.5 m MNT & MNS GeoTIFFs, 20 cm BD ORTHO aerial imagery, and BD TOPO V3 buildings/roads/vegetation) into modular, editable FoxEngine assets and scenes.

## Outputs

- **`Projects/Showcase/Assets/Scenes/nice.json`**: Hero hybrid scene — Google Photorealistic 3D Tiles (26 editable spatial districts + 8 m Riviera hills backdrop, 8.6M tris, 52 BC7 DDS atlases) fused with smooth IGN LiDAR HD ground/road physics colliders (`FoxSurfaces`), BD TOPO building wall colliders, live planar-reflective Mediterranean Sea, `farSunShadow`, 8 reflection probes, and Riviera sun/atmospheric haze.
- **`Projects/Showcase/Assets/Scenes/nice_lidar.json`**: Pure open-data scene (Licence Ouverte / Etalab 2.0) — IGN LiDAR HD 0.5 m MNT + 20 cm BD ORTHO terrain, 4,700 LiDAR-MNS-fitted BD TOPO 3D Mediterranean buildings with procedural Niçois facades/terracotta roofs, and 3,419 real trees extracted from IGN LiDAR HD COPC Class 5 High Vegetation.
- **`Projects/Showcase/Assets/Worlds/Nice/`**:
  - `Photogrammetry/` — 26 editable named district `.gltf` + `.bin` + 4K mipmapped BC7 DDS atlases (e.g. `promenade_jardin_albert`, `place_massena_opera`, `vieux_nice_castle_hill`, `port_lympia_harbor`, `backdrop_mont_boron`)
  - `Colliders/` — 20 smooth 500 m × 500 m IGN LiDAR ground/road colliders tagged per triangle (`road`, `promenade`, `pebble_beach`, `grass`, `rock`, `water_bed`) + 19 BD TOPO building wall colliders
  - `Lidar/` — 20 IGN LiDAR + 20 cm BD ORTHO terrain cells, 19 LiDAR-fitted BD TOPO building cells, `trees_lidar.gltf`
  - `Water/` — `mediterranean_normal.dds` (BC5_UNORM)
  - `surfaces.json` — `FoxSurfaces` grip/bump/sink definitions for Nice asphalt, promenade stone, pebble beach (*galets*), grass, rock, and seabed

## Coordinate Frame

- Origin: `43.6960° N, 7.2735° E`, `Y = 0.0 m` at IGN69 Mediterranean sea level.
- Engine space (left-handed): `+X = East`, `+Y = Up`, `+Z = North` (meters).
- Google WGS84 ellipsoidal elevations are empirically calibrated to IGN69 orthometric elevations via open road histogram-mode matching (~18 cm inlier MAD), and asphalt vertices within ±0.55 m of the smoothed LiDAR road deck are softly conformed so vehicle tires track flush without photogrammetry jitter.

## Re-running or Customizing

Set `GOOGLE_MAPS_API_KEY` in the environment or in the gitignored `.env.local` at the repo root, then run:

```powershell
python -u Tools\External\Geo\fetch_ign_nice.py
python -u Tools\External\Geo\fetch_google_3dtiles.py --hero-ge 2.1 --core-ge 4.5 --backdrop-ge 16.0
python -u Tools\External\Geo\build_ign_lidar.py
python -u Tools\External\Geo\build_google_tiles.py
python -u Tools\External\Geo\build_nice_scenes.py
```

Raw downloads cache in `Cache/Geo/Nice/` (gitignored), so tweaking colors, water clipping, road smoothing, or district splits only requires re-running the `build_*.py` scripts (~30–50 s).
