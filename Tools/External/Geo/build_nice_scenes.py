"""Assemble FoxEngine Level Version 2 scenes for Nice, France:
- Projects/Showcase/Assets/Scenes/nice.json
    Hero hybrid scene: Google Photorealistic 3D Tiles (editable districts + Riviera backdrop)
    fused with IGN LiDAR HD smooth ground/road physics colliders, BD TOPO building colliders,
    live planar-reflective Mediterranean Sea, FarSunShadow, 8 reflection probes, Riviera sun/haze,
    exact Promenade des Anglais CarSpawn + characterSpawn.
- Projects/Showcase/Assets/Scenes/nice_lidar.json
    Pure open-data scene: IGN LiDAR HD 0.5m MNT + 20cm BD ORTHO terrain + LiDAR-MNS-fitted
    BD TOPO 3D Mediterranean buildings + COPC LiDAR trees + same colliders, sea & Riviera sky.
"""

from __future__ import annotations

import json
import math
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from geo_common import (
    CACHE_ROOT,
    CORE_E_MAX,
    CORE_E_MIN,
    CORE_N_MAX,
    CORE_N_MIN,
    PROJECT_ROOT,
    WORLD_OUT_DIR,
    NiceFrame,
)

IGN_CACHE = CACHE_ROOT / "ign"
MOSAIC_CACHE = CACHE_ROOT / "ign_mosaic_1m.npz"
SCENES_DIR = PROJECT_ROOT / "Assets" / "Scenes"


def find_promenade_spawn(frame: NiceFrame, mosaic: dict) -> tuple[list[float], float]:
    """Find an exact spot right on Promenade des Anglais (eastbound toward Castle Hill) using BD TOPO + IGN MNT."""
    e_min = float(mosaic["e_min"])
    n_min = float(mosaic["n_min"])
    step = float(mosaic["step"])
    mnt = mosaic["mnt"]
    ny, nx = mnt.shape

    def z_at(e: float, n: float) -> float:
        ix = int(np.clip(round((e - e_min) / step), 0, nx - 1))
        iy = int(np.clip(round((n - n_min) / step), 0, ny - 1))
        return float(mnt[iy, ix])

    roads_path = IGN_CACHE / "bdtopo_roads.geojson"
    best_pt = None
    best_yaw = 75.0  # East-northeast along Promenade
    best_score = 1e9

    if roads_path.exists():
        fc = json.loads(roads_path.read_text(encoding="utf-8"))
        for feat in fc.get("features", []):
            p = feat.get("properties", {})
            name = (p.get("nom_voie_ban_gauche") or p.get("nom_collaboratif_gauche") or "").lower()
            if "promenade des anglais" not in name and "quai des etats" not in name and "quai des états" not in name:
                continue
            geom = feat.get("geometry") or {}
            lines = [geom["coordinates"]] if geom.get("type") == "LineString" else (geom.get("coordinates") or [])
            for line in lines:
                arr = np.asarray(line, dtype=np.float64)
                if len(arr) < 2:
                    continue
                es, ns, _ = frame.l93_to_enu(arr[:, 0], arr[:, 1], 0.0)
                for i in range(len(es) - 1):
                    em = 0.5 * (es[i] + es[i + 1])
                    nm = 0.5 * (ns[i] + ns[i + 1])
                    # Prefer Promenade des Anglais around E=-500..-150 (facing straight toward Castle Hill!)
                    score = abs(em - (-350.0)) + abs(nm - (-120.0))
                    if score < best_score:
                        de = es[i + 1] - es[i]
                        dn = ns[i + 1] - ns[i]
                        if math.hypot(de, dn) < 1.0:
                            continue
                        # Ensure eastbound (+E)
                        if de < 0:
                            de, dn = -de, -dn
                        # FoxEngine yaw: 0 deg = +Z (North), +90 deg = +X (East)
                        yaw_deg = math.degrees(math.atan2(de, dn))
                        best_score = score
                        best_pt = (float(em), float(nm))
                        best_yaw = float(yaw_deg)

    if best_pt is None:
        best_pt = (-350.0, -120.0)
    e, n = best_pt
    z = z_at(e, n)
    print(f"Promenade des Anglais spawn: E={e:.2f}, Y={z:.2f}, N={n:.2f}, yaw={best_yaw:.1f} deg", flush=True)
    return [round(e, 3), round(z, 3), round(n, 3)], round(best_yaw, 2)


def make_common_settings(spawn_pos: list[float], mosaic: dict) -> dict:
    e_min = float(mosaic["e_min"])
    n_min = float(mosaic["n_min"])
    step = float(mosaic["step"])
    mnt = mosaic["mnt"]
    ny, nx = mnt.shape

    def z_at(e: float, n: float) -> float:
        ix = int(np.clip(round((e - e_min) / step), 0, nx - 1))
        iy = int(np.clip(round((n - n_min) / step), 0, ny - 1))
        return max(1.0, float(mnt[iy, ix]))

    # 8 reflection probes across Nice's iconic districts
    probe_specs = [
        ("Promenade West",   -700.0, -150.0, 350.0, 25.0, 220.0),
        ("Promenade Center", -250.0, -100.0, 280.0, 25.0, 200.0),
        ("Place Massena",    -220.0,  160.0, 240.0, 30.0, 220.0),
        ("Vieux-Nice",        160.0,   50.0, 240.0, 35.0, 260.0),
        ("Castle Hill",       500.0,  -40.0, 220.0, 60.0, 240.0),
        ("Quai Rauba Capeu",  520.0, -320.0, 220.0, 25.0, 180.0),
        ("Port Lympia",       880.0,   40.0, 280.0, 35.0, 300.0),
        ("Jean Medecin",     -150.0,  620.0, 350.0, 35.0, 320.0),
    ]
    probes = []
    for _, pe, pn, hx, hy, hz in probe_specs:
        pz = z_at(pe, pn) + 6.0
        probes.append({
            "position": [round(pe, 2), round(pz, 2), round(pn, 2)],
            "extents": [hx, hy, hz],
            "blendDistance": 20.0,
        })

    return {
        "environment": {
            "iblIntensity": 1.0,
            "diffuseIBLSaturation": 0.15,
            "skyMode": "procedural",
        },
        "farSunShadow": {
            "texelSize": 0.75,
            "maxResolution": 4096,
        },
        "physics": {
            "floor": {
                "min": [-4000.0, -6.0, -4000.0],
                "max": [4000.0, -5.0, 4000.0],
                "friction": 0.9,
                "restitution": 0.05,
                "surface": "water_bed",
            },
            "surfaces": "Assets/Worlds/Nice/surfaces.json",
            "characterSpawn": [spawn_pos[0], round(spawn_pos[1] + 0.5, 3), round(spawn_pos[2] - 10.0, 3)],
            "gravity": True,
        },
        "reflectionProbes": probes,
        "fog": {
            "enabled": True,
            "density": 0.00028,
            "anisotropy": 0.52,
            "scatterIntensity": 0.35,
            "steps": 48,
            "maxDistance": 2800.0,
            "ambientColor": [0.68, 0.78, 0.90],
            "ambientIntensity": 0.45,
            "heightFalloff": 0.006,
            "heightBase": 0.0,
            "noiseStrength": 0.05,
            "noiseScale": 0.003,
            "noiseSpeed": 0.12,
            "nearClearDistance": 80.0,
            "distanceDensity": 1.4,
        },
    }


def make_base_entities(
    spawn_pos: list[float],
    spawn_yaw: float,
    water_normal: str,
    include_car_spawn: bool = True,
) -> tuple[list[dict], int]:
    eid = 1

    def next_id() -> str:
        nonlocal eid
        s = f"{eid:016x}"
        eid += 1
        return s

    entities: list[dict] = [
        # Iconic elevated postcard camera overlooking Promenade des Anglais, Baie des Anges, Vieux-Nice & Castle Hill
        {
            "id": next_id(),
            "name": "Main Camera",
            "components": {
                "camera": {
                    "eye": [-620.0, 115.0, -390.0],
                    "yaw": 62.0,
                    "pitch": -11.5,
                    "nearZ": 0.15,
                    "farZ": 6500.0,
                    "primary": True,
                }
            },
        },
        # Golden Mediterranean afternoon sun from the southwest, raking across Vieux-Nice & Castle Hill cliffs
        {
            "id": next_id(),
            "name": "Riviera Sun",
            "components": {
                "directionalLight": {
                    "elevation": 34.0,
                    "azimuth": -130.0,
                    "intensity": 2.6,
                    "color": [1.0, 0.94, 0.84],
                }
            },
        },
        # Live planar-reflective Mediterranean Sea at Y=0.0m covering Baie des Anges & Port Lympia
        {
            "id": next_id(),
            "name": "Mediterranean Sea",
            "components": {
                "planeRenderer": {
                    "position": [0.0, 0.0, -1450.0],
                    "halfSizeX": 4500.0,
                    "halfSizeZ": 2650.0,
                    "material": {
                        "tint": [0.025, 0.12, 0.205],
                        "reflectionMode": "planar",
                        "reflectionStrength": 0.72,
                        "reflectionResolutionScale": 0.5,
                        "roughnessScale": 0.10,
                        "metallicScale": 0.04,
                    },
                }
            },
        },
    ]

    if include_car_spawn:
        # Check if Porsche911GT3R meshes exist locally so CarSpawn doesn't block free-fly on clones without vehicle meshes
        porsche_mesh = PROJECT_ROOT / "Assets" / "Vehicles" / "Porsche911GT3R" / "body.gltf"
        if porsche_mesh.exists():
            entities.append({
                "id": next_id(),
                "name": "Promenade Car Spawn",
                "actor": "Assets/Scripts/Actors/CarSpawn.lua",
                "components": {
                    "transform": {
                        "position": [spawn_pos[0], round(spawn_pos[1] + 0.15, 3), spawn_pos[2]],
                        "rotationDegrees": [0.0, spawn_yaw, 0.0],
                    }
                },
                "properties": {
                    "line_assist": False,
                },
            })
        else:
            print("Note: Porsche911GT3R meshes not present in this worktree; omitting CarSpawn so free-fly/walk works cleanly (you can add CarSpawn in FoxEditor once vehicle meshes are imported).", flush=True)

    return entities, eid


def add_mesh_entity(
    entities: list[dict],
    eid: int,
    name: str,
    mesh_path: str,
    *,
    visible: bool = True,
    collision: bool = False,
    cast_shadows: bool = True,
) -> int:
    mr: dict = {
        "mesh": mesh_path,
        "castShadows": cast_shadows,
    }
    if collision:
        mr["collision"] = True
    if not visible:
        mr["visible"] = False
    entities.append({
        "id": f"{eid:016x}",
        "name": name,
        "components": {
            "transform": {
                "position": [0.0, 0.0, 0.0],
                "rotationDegrees": [0.0, 0.0, 0.0],
                "scale": [1.0, 1.0, 1.0],
            },
            "meshRenderer": mr,
        },
    })
    return eid + 1


def register_scenes_in_project(scene_rel_paths: list[str]) -> None:
    proj_path = PROJECT_ROOT / "project.json"
    text = proj_path.read_text(encoding="utf-8")
    changed = False
    for rel in scene_rel_paths:
        if f'"{rel}"' in text:
            continue
        # Insert before the closing bracket of "scenes": [ ... ]
        marker = '"Assets/Scenes/daytona.json"'
        if marker in text:
            text = text.replace(marker, f'{marker},\n    "{rel}"', 1)
            changed = True
    if changed:
        proj_path.write_text(text, encoding="utf-8")
        print(f"Registered scenes in {proj_path.relative_to(PROJECT_ROOT.parents[1])}", flush=True)


def main() -> None:
    frame = NiceFrame()
    mosaic = dict(np.load(MOSAIC_CACHE))
    ign = json.loads((WORLD_OUT_DIR / "ign_manifest.json").read_text(encoding="utf-8"))
    google_path = WORLD_OUT_DIR / "google_manifest.json"
    google = json.loads(google_path.read_text(encoding="utf-8")) if google_path.exists() else None

    spawn_pos, spawn_yaw = find_promenade_spawn(frame, mosaic)
    settings = make_common_settings(spawn_pos, mosaic)
    water_normal = ign["water_normal"]

    # 1. Hero Scene: nice.json (Google Photorealistic 3D Tiles + IGN LiDAR Smooth Colliders + Mediterranean Sea)
    if google is not None:
        entities, eid = make_base_entities(spawn_pos, spawn_yaw, water_normal, include_car_spawn=True)

        # Photogrammetry districts (visual, cast shadows, no lumpy photogrammetry collision)
        for d in google["districts"]:
            label = f"Nice {'Backdrop' if d['backdrop'] else 'District'}: {d['name']}"
            eid = add_mesh_entity(
                entities, eid, label, d["mesh"],
                visible=True, collision=False, cast_shadows=not d["backdrop"],
            )

        # Smooth IGN LiDAR HD ground/road physics colliders (invisible, collision=True, tagged with FoxSurfaces)
        for cell in ign["cells"]:
            eid = add_mesh_entity(
                entities, eid, f"LiDAR Ground Collider {cell['tag']}", cell["collider"],
                visible=False, collision=True, cast_shadows=False,
            )

        # Clean IGN BD TOPO building wall colliders (invisible, collision=True)
        for col_path in ign.get("building_colliders", []):
            tag = Path(col_path).stem
            eid = add_mesh_entity(
                entities, eid, f"Building Wall Collider {tag}", col_path,
                visible=False, collision=True, cast_shadows=False,
            )

        nice_scene = {
            "format": "FoxLevel",
            "version": 2,
            "name": "Nice, France",
            "settings": settings,
            "entities": entities,
        }
        out_hero = SCENES_DIR / "nice.json"
        out_hero.write_text(json.dumps(nice_scene, indent=2), encoding="utf-8")
        print(f"Wrote hero scene {out_hero.name} ({len(entities)} entities)", flush=True)

    # 2. Pure Open-Data Scene: nice_lidar.json (IGN LiDAR HD MNT + 20cm BD ORTHO + LiDAR Buildings + COPC Trees)
    entities_l, eid_l = make_base_entities(spawn_pos, spawn_yaw, water_normal, include_car_spawn=False)

    for cell in ign["cells"]:
        if cell.get("lidar_terrain"):
            eid_l = add_mesh_entity(
                entities_l, eid_l, f"IGN LiDAR Terrain {cell['tag']}", cell["lidar_terrain"],
                visible=True, collision=False, cast_shadows=True,
            )
        eid_l = add_mesh_entity(
            entities_l, eid_l, f"LiDAR Ground Collider {cell['tag']}", cell["collider"],
            visible=False, collision=True, cast_shadows=False,
        )

    for bldg_path in ign.get("lidar_buildings", []):
        tag = Path(bldg_path).stem
        eid_l = add_mesh_entity(
            entities_l, eid_l, f"IGN LiDAR Buildings {tag}", bldg_path,
            visible=True, collision=True, cast_shadows=True,
        )

    if ign.get("lidar_trees"):
        eid_l = add_mesh_entity(
            entities_l, eid_l, "IGN LiDAR HD Trees (COPC Class 5)", ign["lidar_trees"],
            visible=True, collision=False, cast_shadows=True,
        )

    nice_lidar_scene = {
        "format": "FoxLevel",
        "version": 2,
        "name": "Nice, France (IGN LiDAR HD Open Data)",
        "settings": settings,
        "entities": entities_l,
    }
    out_lidar = SCENES_DIR / "nice_lidar.json"
    out_lidar.write_text(json.dumps(nice_lidar_scene, indent=2), encoding="utf-8")
    print(f"Wrote open-data LiDAR scene {out_lidar.name} ({len(entities_l)} entities)", flush=True)

    register_scenes_in_project(["Assets/Scenes/nice.json", "Assets/Scenes/nice_lidar.json"])


if __name__ == "__main__":
    main()
