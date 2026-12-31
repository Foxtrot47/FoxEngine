# Assets

Levels load asynchronously: `LevelLoadOperation` prepares files on worker threads and uploads on the main thread; `AssetManager` caches by path and drops what the current scene does not use.

## Levels

`Assets/Scenes/*.json`, normally written by the editor:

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

- `settings` takes `environment`, `physics`, `colorGrading`, `fog` and `reflectionProbes`; anything else is an error. Other rendering settings are the project's.
- `reflectionProbes`: `[{ "position", "extents", "blendDistance" }]`, extents being half sizes; the first 8 are used.
- Transforms use `rotationDegrees` (Lua spells it `rotation`).
- `meshRenderer` options: `collision` (static collider from the opaque parts), `visible: false` (collider only), `emissiveIntensity`, and `emissiveExposureWeight` (0–1, how far emission follows exposure).

## Meshes

glTF is read natively (cgltf); FBX, OBJ and the rest go through Assimp. Draco and meshopt compression are rejected. Output is left-handed, Y up, with node transforms baked.

The first load cooks a mesh to `Cache/Meshes/*.fxmesh` (`FoxCook` does it ahead of time). It is cooked again when the source, a side file or the importer changes; raise `k_meshCacheVersion` when the format does. Without its source, a mesh loads from the cooked file.

## Materials

Metallic-roughness, specular-glossiness and clearcoat come from glTF. `alphaCutoff` makes a hard-edged cutout; `BLEND` materials are sorted and drawn last.

Engine features sit in the material's `extras.fox`:

| Key | Effect |
|---|---|
| `detailAlbedo`, `detailNormal` | Tiled detail maps; `detailAlbedo.neutral` is the value that changes nothing |
| `worldUV` | Maps the named texture slots by world X/Z |
| `decal` | Mesh decal over the surface below: `true`, or `{ "order": n }` (higher draws on top) |
| `billboard: "cylindrical"` | Cards that turn to the camera; needs a `_BILLBOARD` attribute, uses UV set 2 |
| `vertexTint` | Multiplies vertex colour in: `"multiply"` everywhere, `"albedoAlphaMask"` where the albedo's alpha allows |
| `clearcoatMask: "albedoAlpha"` | Takes the clearcoat mask from the albedo's alpha |
| `material` | Path of a `.foxmat` terrain material |

**Terrain** (`.foxmat`): up to four tiled layers blended by a splat map (B, C, D over A by its R, G, B), with an optional colour overlay. Texture paths are relative to the file; an invalid one logs why and the glTF material is used.

```json
{ "format": "FoxMaterial", "version": 1, "type": "terrain",
  "layers": [ { "albedo": "grass.dds", "normal": "grass_n.dds", "worldScale": 0.25 } ],
  "albedoAlphaIsRoughness": true,
  "splat": { "texture": "splat.dds", "uvSet": 1 },
  "overlay": { "texture": "tint.dds", "uvSet": 0, "strength": 1.0 } }
```

## Textures

DDS, HDR, PNG, JPEG, TGA and BMP load directly. Ship block-compressed DDS:

```powershell
FoxCook texture --out <dir> <image-or-directory>...   # --help lists formats, resizing and alpha coverage
```

## Content storage

Cars and tracks extracted from other games never go into Git. `Tools/content.py` keeps them on Google Drive as packs, one directory each, such as `Assets/Tracks/Daytona`. `Projects/Showcase/content.json` names the version of every pack and is committed, so each branch gets its own files.

```powershell
python Tools/content.py status                                     # what is missing, outdated or changed
python Tools/content.py pull [Assets/Tracks/Daytona]               # download; without a name, everything
python Tools/content.py push Assets/Vehicles/Porsche911GT3R        # upload a new or changed pack
```

- After a push, commit `content.json`. After switching branches, pull.
- A pack holds what `.gitignore` excludes in its directory. Files Git tracks, such as `vehicle.json`, stay in Git, so check the ignore rules before importing from a new game.
- Pull keeps files changed here unless given `--force`. Old versions stay on Drive.
- Setup, once per machine: install [rclone](https://rclone.org/drive/) and create a Google Drive remote called `gdrive` with `rclone config`. `FOX_CONTENT_REMOTE` selects another location.

## Particles

Emitter presets are JSON files in `Assets/Particles/Presets/`. An emitter is additive or alpha-blended, textured (flipbook) or a procedural ember, and can stretch along its velocity for tracers. Colours above 1 bloom.
