"""Build IGN France LiDAR HD assets for Nice, France:
1. Unified 0.5m MNT & MNS mosaic + 1.0m BD TOPO surface classification (cached for Google fusion)
2. Smooth drivable/walkable ground colliders tagged per-triangle with FoxSurfaces
3. Clean BD TOPO building wall colliders
4. Standalone 20cm BD ORTHO + LiDAR MNT terrain cells
5. Standalone LiDAR-MNS-sculpted BD TOPO 3D buildings (Mediterranean Nice palette)
6. Real Nice trees/palms extracted from IGN LiDAR HD COPC LAZ Class 5 High Vegetation
7. Seamless Mediterranean Sea wave normal map (BC5_UNORM DDS)
"""

from __future__ import annotations

import json
import math
import sys
from pathlib import Path

import numpy as np
import tifffile
from PIL import Image, ImageDraw
from scipy.ndimage import gaussian_filter, maximum_filter
from shapely.geometry import LineString, Polygon, shape

sys.path.insert(0, str(Path(__file__).resolve().parent))
from geo_common import (
    CACHE_ROOT,
    CORE_E_MAX,
    CORE_E_MIN,
    CORE_N_MAX,
    CORE_N_MIN,
    WORLD_OUT_DIR,
    NiceFrame,
    encode_dds_batch,
    write_fox_gltf,
)

IGN_CACHE = CACHE_ROOT / "ign"
MOSAIC_CACHE = CACHE_ROOT / "ign_mosaic_1m.npz"

# Surface IDs in surface_map
SURF_WATER = 0
SURF_ROAD = 1
SURF_BEACH = 2
SURF_GRASS = 3
SURF_PROMENADE = 4
SURF_ROCK = 5

SURF_NAMES = {
    SURF_WATER: "water_bed",
    SURF_ROAD: "road",
    SURF_BEACH: "pebble_beach",
    SURF_GRASS: "grass",
    SURF_PROMENADE: "promenade",
    SURF_ROCK: "rock",
}


def read_geotiff_l93(path: Path) -> tuple[np.ndarray, float, float, float, float]:
    """Return (data_f32 [H, W], x_origin, y_origin_top, px_w, px_h_pos)."""
    with tifffile.TiffFile(path) as tf:
        page = tf.pages[0]
        arr = page.asarray().astype(np.float32)
        tags = page.tags
        scale = tags["ModelPixelScaleTag"].value
        tie = tags["ModelTiepointTag"].value
        px_w, px_h = float(scale[0]), float(scale[1])
        x0, y0_top = float(tie[3]), float(tie[4])
    return arr, x0, y0_top, px_w, px_h


def build_enu_mosaic(frame: NiceFrame, step: float = 1.0) -> dict:
    """Resample IGN 0.5m MNT & MNS GeoTIFFs into an exact ENU grid over the Nice core (+100m margin)."""
    e_min, e_max = CORE_E_MIN - 100.0, CORE_E_MAX + 100.0
    n_min, n_max = CORE_N_MIN - 100.0, CORE_N_MAX + 100.0
    nx = int(round((e_max - e_min) / step)) + 1
    ny = int(round((n_max - n_min) / step)) + 1

    es = np.linspace(e_min, e_max, nx, dtype=np.float64)
    ns = np.linspace(n_min, n_max, ny, dtype=np.float64)
    EE, NN = np.meshgrid(es, ns)  # shape (ny, nx)
    print(f"Projecting {ny}x{nx} ENU grid ({ny*nx:,d} cells at {step}m) to Lambert-93...", flush=True)
    X93, Y93 = frame.enu_to_l93(EE, NN, 0.0)

    def sample_folder(folder: Path) -> np.ndarray:
        out = np.full((ny, nx), np.nan, dtype=np.float32)
        tifs = sorted(folder.glob("*.tif"))
        print(f"  Sampling {len(tifs)} GeoTIFFs from {folder.name}...", flush=True)
        for p in tifs:
            arr, x0, y0_top, px_w, px_h = read_geotiff_l93(p)
            h, w = arr.shape
            x1 = x0 + w * px_w
            y1_bot = y0_top - h * px_h
            mask = (X93 >= x0) & (X93 < x1) & (Y93 > y1_bot) & (Y93 <= y0_top)
            if not np.any(mask):
                continue
            # Bilinear sampling in tile pixel coordinates
            fx = (X93[mask] - x0) / px_w - 0.5
            fy = (y0_top - Y93[mask]) / px_h - 0.5
            fx = np.clip(fx, 0.0, w - 1.001)
            fy = np.clip(fy, 0.0, h - 1.001)
            ix = fx.astype(np.int32)
            iy = fy.astype(np.int32)
            dx = (fx - ix).astype(np.float32)
            dy = (fy - iy).astype(np.float32)
            v00 = arr[iy, ix]
            v10 = arr[iy, ix + 1]
            v01 = arr[iy + 1, ix]
            v11 = arr[iy + 1, ix + 1]
            # Treat extreme nodata (< -100 or > 4000) as invalid
            valid = (v00 > -100) & (v10 > -100) & (v01 > -100) & (v11 > -100) & (v00 < 4000) & (v11 < 4000)
            interp = (v00 * (1 - dx) * (1 - dy) + v10 * dx * (1 - dy) +
                      v01 * (1 - dx) * dy + v11 * dx * dy)
            vals = np.where(valid, interp, np.nan)
            cur = out[mask]
            out[mask] = np.where(np.isnan(cur), vals, cur)
        return out

    mnt = sample_folder(IGN_CACHE / "mnt")
    mns = sample_folder(IGN_CACHE / "mns")

    # Classify sea/nodata: IGN MNT is NaN or <= 0.15m over the Mediterranean Sea
    is_sea = np.isnan(mnt) | (mnt <= 0.18)
    mnt_filled = np.where(is_sea, -2.5, mnt).astype(np.float32)
    mns_filled = np.where(np.isnan(mns) | is_sea, -2.5, mns).astype(np.float32)

    # Smooth coastal seabed transition gently so shoreline slopes cleanly underwater
    sea_dist = gaussian_filter(is_sea.astype(np.float32), sigma=4.0)
    mnt_filled = np.where(is_sea, -0.35 - 3.0 * np.clip(sea_dist, 0.0, 1.0), mnt_filled).astype(np.float32)

    # Rasterize BD TOPO roads & vegetation into surface map (ny, nx)
    print("Rasterizing BD TOPO roads, vegetation, and coastal surfaces...", flush=True)
    surf = np.full((ny, nx), SURF_PROMENADE, dtype=np.uint8)
    surf[is_sea] = SURF_WATER

    # Steep cliffs (>35 deg) -> rock
    gy, gx = np.gradient(mnt_filled, step)
    slope = np.hypot(gx, gy)
    surf[(~is_sea) & (slope > 0.70)] = SURF_ROCK

    # Beach pebbles: low elevation strip right next to the sea (0.18m < z < 4.0m, south of N=200)
    near_sea = gaussian_filter(is_sea.astype(np.float32), sigma=18.0) > 0.05
    surf[(~is_sea) & near_sea & (mnt_filled < 4.2) & (NN < 250.0)] = SURF_BEACH

    # Helper to draw GeoJSON features in ENU onto a PIL mask (row 0 = n_min -> flipped later or direct)
    def enu_to_px(e_arr: np.ndarray, n_arr: np.ndarray) -> list[tuple[float, float]]:
        px = (e_arr - e_min) / step
        py = (n_arr - n_min) / step
        return list(zip(px.tolist(), py.tolist()))

    # Vegetation polygons -> grass
    veg_path = IGN_CACHE / "bdtopo_vegetation.geojson"
    if veg_path.exists():
        veg_img = Image.new("L", (nx, ny), 0)
        draw = ImageDraw.Draw(veg_img)
        veg_fc = json.loads(veg_path.read_text(encoding="utf-8"))
        for feat in veg_fc.get("features", []):
            geom = feat.get("geometry")
            if not geom:
                continue
            gtype = geom["type"]
            polys = [geom["coordinates"]] if gtype == "Polygon" else (geom["coordinates"] if gtype == "MultiPolygon" else [])
            for poly in polys:
                if not poly or not poly[0]:
                    continue
                ring = np.asarray(poly[0], dtype=np.float64)
                e, n, _ = frame.l93_to_enu(ring[:, 0], ring[:, 1], 0.0)
                pts = enu_to_px(e, n)
                if len(pts) >= 3:
                    draw.polygon(pts, fill=255)
        veg_mask = np.asarray(veg_img) > 127
        surf[(~is_sea) & veg_mask & (surf != SURF_ROCK)] = SURF_GRASS

    # Road centerlines -> road (highest priority on land!)
    road_img = Image.new("L", (nx, ny), 0)
    draw = ImageDraw.Draw(road_img)
    roads_fc = json.loads((IGN_CACHE / "bdtopo_roads.geojson").read_text(encoding="utf-8"))
    for feat in roads_fc.get("features", []):
        p = feat.get("properties", {})
        nature = (p.get("nature") or "").lower()
        if "escalier" in nature or "sentier" in nature or "chemin" in nature:
            continue
        geom = feat.get("geometry")
        if not geom:
            continue
        lines = [geom["coordinates"]] if geom["type"] == "LineString" else (geom["coordinates"] if geom["type"] == "MultiLineString" else [])
        width_m = float(p.get("largeur_de_chaussee") or 6.0)
        # Widen major boulevards slightly (Promenade des Anglais dual carriageway)
        imp = str(p.get("importance") or "5")
        if imp in ("1", "2", "3"):
            width_m = max(width_m, 11.0)
        else:
            width_m = max(width_m, 5.5)
        px_w = max(4, int(round((width_m + 1.5) / step)))
        for line in lines:
            arr = np.asarray(line, dtype=np.float64)
            if len(arr) < 2:
                continue
            e, n, _ = frame.l93_to_enu(arr[:, 0], arr[:, 1], 0.0)
            pts = enu_to_px(e, n)
            draw.line(pts, fill=255, width=px_w, joint="curve")
    road_mask = (np.asarray(road_img) > 127) & (~is_sea)
    surf[road_mask] = SURF_ROAD

    # Gently smooth the bare-earth MNT along road corridors for jitter-free high-speed driving
    mnt_smooth_road = gaussian_filter(mnt_filled, sigma=2.2)
    road_blend = gaussian_filter(road_mask.astype(np.float32), sigma=2.0)
    mnt_drive = (mnt_filled * (1.0 - road_blend) + mnt_smooth_road * road_blend).astype(np.float32)
    # Keep sea untouched
    mnt_drive = np.where(is_sea, mnt_filled, mnt_drive).astype(np.float32)

    data = {
        "e_min": np.float64(e_min),
        "e_max": np.float64(e_max),
        "n_min": np.float64(n_min),
        "n_max": np.float64(n_max),
        "step": np.float64(step),
        "mnt": mnt_drive,
        "mnt_raw": mnt_filled,
        "mns": mns_filled,
        "surf": surf,
    }
    np.savez_compressed(MOSAIC_CACHE, **data)
    print(f"Saved IGN ENU mosaic cache to {MOSAIC_CACHE} ({MOSAIC_CACHE.stat().st_size / 1e6:.1f} MB)", flush=True)
    return data


def sample_ortho_patch(frame: NiceFrame, e0: float, e1: float, n0: float, n1: float, res: int = 2048) -> Image.Image:
    """Warp IGN 20cm BD ORTHO Lambert-93 tiles into an exact ENU cell image (top = n1, bottom = n0)."""
    es = np.linspace(e0, e1, res, dtype=np.float64)
    # Row 0 of texture (V=0) corresponds to N=n1 (top/north), row res-1 (V=1) to N=n0 (south)
    ns = np.linspace(n1, n0, res, dtype=np.float64)
    EE, NN = np.meshgrid(es, ns)
    X93, Y93 = frame.enu_to_l93(EE, NN, 0.0)

    out = np.full((res, res, 3), (38, 72, 102), dtype=np.uint8)  # Mediterranean blue fallback over sea
    ortho_dir = IGN_CACHE / "ortho"
    gx_min = int(X93.min() // 500) * 500
    gx_max = int(X93.max() // 500) * 500
    gy_min = int(Y93.min() // 500) * 500
    gy_max = int(Y93.max() // 500) * 500

    for gx in range(gx_min, gx_max + 1, 500):
        for gy in range(gy_min, gy_max + 1, 500):
            p = ortho_dir / f"ortho_{gx}_{gy}.jpg"
            if not p.exists():
                continue
            mask = (X93 >= gx) & (X93 < gx + 500.0) & (Y93 >= gy) & (Y93 < gy + 500.0)
            if not np.any(mask):
                continue
            tile_arr = np.asarray(Image.open(p).convert("RGB"))
            th, tw, _ = tile_arr.shape
            ix = np.clip(((X93[mask] - gx) / 500.0 * tw).astype(np.int32), 0, tw - 1)
            iy = np.clip(((gy + 500.0 - Y93[mask]) / 500.0 * th).astype(np.int32), 0, th - 1)
            out[mask] = tile_arr[iy, ix]

    return Image.fromarray(out, mode="RGB")


def write_surfaces_json() -> None:
    out = WORLD_OUT_DIR / "surfaces.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    doc = {
        "format": "FoxSurfaces",
        "version": 1,
        "_notes": [
            "Nice, France ground surfaces mapped from IGN BD TOPO V3 roads/vegetation and LiDAR HD coastline."
        ],
        "surfaces": {
            "road":         {"type": "road",   "grip": 0.98, "bump": [0.0005, 0.8]},
            "promenade":    {"type": "runoff", "grip": 0.94, "bump": [0.002, 1.0],  "legal": False},
            "pebble_beach": {"type": "gravel", "grip": 0.58, "rollingResistance": 0.24, "bump": [0.08, 1.8], "sink": 0.04, "legal": False},
            "grass":        {"type": "grass",  "grip": 0.50, "rollingResistance": 0.08, "bump": [0.05, 2.0], "sink": 0.025, "legal": False},
            "rock":         {"type": "other",  "grip": 0.72, "bump": [0.04, 1.2],   "legal": False},
            "water_bed":    {"type": "gravel", "grip": 0.35, "rollingResistance": 0.35, "bump": [0.05, 2.0], "sink": 0.10, "legal": False},
        },
    }
    out.write_text(json.dumps(doc, indent=2), encoding="utf-8")
    print(f"Wrote {out.relative_to(WORLD_OUT_DIR.parents[2])}", flush=True)


def build_colliders_and_lidar_terrain(frame: NiceFrame, mosaic: dict) -> list[dict]:
    """Build 500m x 500m cells for:
    - Smooth LiDAR ground/road physics colliders (with per-triangle FoxSurfaces)
    - Textured 20cm BD ORTHO + LiDAR MNT standalone terrain meshes
    """
    e_min = float(mosaic["e_min"])
    n_min = float(mosaic["n_min"])
    step = float(mosaic["step"])
    mnt = mosaic["mnt"]
    surf = mosaic["surf"]
    ny, nx = mnt.shape

    cell_size = 500.0
    collider_dir = WORLD_OUT_DIR / "Colliders"
    lidar_dir = WORLD_OUT_DIR / "Lidar"
    tex_dir = lidar_dir / "textures"
    collider_dir.mkdir(parents=True, exist_ok=True)
    tex_dir.mkdir(parents=True, exist_ok=True)

    dds_tasks: list[tuple[Image.Image, Path, str]] = []
    manifest_cells: list[dict] = []

    e_starts = np.arange(CORE_E_MIN, CORE_E_MAX, cell_size)
    n_starts = np.arange(CORE_N_MIN, CORE_N_MAX, cell_size)

    for e0 in e_starts:
        e1 = min(e0 + cell_size, CORE_E_MAX)
        for n0 in n_starts:
            n1 = min(n0 + cell_size, CORE_N_MAX)
            tag = f"e{int(e0):+05d}_n{int(n0):+05d}"

            # Sample 2.0 m grid for crisp yet fast collider & terrain (250x250 = 62k quads per 500m cell)
            c_step = 2.0
            ce = np.arange(e0, e1 + 0.01, c_step, dtype=np.float64)
            cn = np.arange(n0, n1 + 0.01, c_step, dtype=np.float64)
            gw, gh = len(ce), len(cn)
            EE, NN = np.meshgrid(ce, cn)

            ix = np.clip(np.round((EE - e_min) / step).astype(np.int32), 0, nx - 1)
            iy = np.clip(np.round((NN - n_min) / step).astype(np.int32), 0, ny - 1)
            UU = mnt[iy, ix].copy()
            SS = surf[iy, ix]
            # Keep open-sea seabed cleanly below the Y=0.0 Mediterranean Sea plane (no LiDAR wave flecks!)
            UU = np.where((SS == SURF_WATER) | ((NN < -160.0) & (UU < 0.65)), np.minimum(UU, -1.8), UU)

            # glTF right-handed (+E, +U, -N)
            pos = np.stack([EE, UU, -NN], axis=-1).reshape(-1, 3).astype(np.float32)
            # UV: u = (E - e0)/(e1 - e0), v = (n1 - N)/(n1 - n0) so north is top of image
            u_coord = ((EE - e0) / (e1 - e0)).astype(np.float32)
            v_coord = ((n1 - NN) / (n1 - n0)).astype(np.float32)
            uv = np.stack([u_coord, v_coord], axis=-1).reshape(-1, 2)

            # Build CCW upward-facing triangles in glTF (+E, +U, -N):
            # v00=(r, c) SW, v10=(r, c+1) SE, v01=(r+1, c) NW, v11=(r+1, c+1) NE
            # (v10 - v00) x (v11 - v00) = (+E) x (+E - N) = (+E) x (-N) -> +U in right-handed!
            rr, cc = np.meshgrid(np.arange(gh - 1, dtype=np.uint32), np.arange(gw - 1, dtype=np.uint32), indexing="ij")
            v00 = rr * gw + cc
            v10 = v00 + 1
            v01 = v00 + gw
            v11 = v01 + 1
            t1 = np.stack([v00, v10, v11], axis=-1).reshape(-1, 3)
            t2 = np.stack([v00, v11, v01], axis=-1).reshape(-1, 3)
            all_tris = np.concatenate([t1, t2], axis=0)
            quad_surf = SS[:-1, :-1].reshape(-1)
            tri_surf = np.concatenate([quad_surf, quad_surf], axis=0)

            # 1) Ground Physics Collider split by FoxSurface material
            col_prims = []
            for sid, sname in SURF_NAMES.items():
                sel = tri_surf == sid
                if not np.any(sel):
                    continue
                sub_tris = all_tris[sel]
                used, remap = np.unique(sub_tris, return_inverse=True)
                col_prims.append({
                    "pos": pos[used],
                    "tris": remap.reshape(-1, 3).astype(np.uint32),
                    "material": {
                        "name": f"surf_{sname}",
                        "base_color_factor": [0.4, 0.4, 0.4, 1.0],
                        "roughness": 0.9,
                        "surface": sname,
                    },
                })
            col_path = collider_dir / f"ground_{tag}.gltf"
            write_fox_gltf(col_path, f"nice_collider_{tag}", col_prims)

            # 2) Standalone 20cm BD ORTHO + IGN LiDAR MNT Terrain Cell (only if cell has land or shallow coast)
            has_land = bool(np.any(SS != SURF_WATER))
            terrain_rel = None
            if has_land:
                ortho_img = sample_ortho_patch(frame, e0, e1, n0, n1, res=2048)
                dds_name = f"ortho_{tag}.dds"
                dds_tasks.append((ortho_img, tex_dir / dds_name, "BC7_UNORM_SRGB"))
                t_path = lidar_dir / f"terrain_{tag}.gltf"
                write_fox_gltf(t_path, f"nice_lidar_terrain_{tag}", [{
                    "pos": pos,
                    "uv": uv,
                    "tris": all_tris.astype(np.uint32),
                    "material": {
                        "name": f"lidar_ortho_{tag}",
                        "base_color_uri": f"textures/{dds_name}",
                        "roughness": 0.92,
                        "metallic": 0.0,
                    },
                }])
                terrain_rel = f"Assets/Worlds/Nice/Lidar/terrain_{tag}.gltf"

            manifest_cells.append({
                "tag": tag,
                "bounds": [float(e0), float(e1), float(n0), float(n1)],
                "has_land": has_land,
                "collider": f"Assets/Worlds/Nice/Colliders/ground_{tag}.gltf",
                "lidar_terrain": terrain_rel,
            })

    print(f"Encoding {len(dds_tasks)} 20cm BD ORTHO terrain textures to BC7 DDS...", flush=True)
    encode_dds_batch(dds_tasks, workers=8)
    print(f"Built {len(manifest_cells)} IGN LiDAR collider + BD ORTHO terrain cells!", flush=True)
    return manifest_cells


def build_mediterranean_palette_textures() -> dict[str, dict]:
    """Generate crisp procedural Mediterranean facade (Niçois stucco + shuttered windows),
    terracotta roof tile, and pine/palm foliage BC7 DDS textures for nice_lidar.json."""
    tex_dir = WORLD_OUT_DIR / "Lidar" / "textures"
    tex_dir.mkdir(parents=True, exist_ok=True)
    rng = np.random.default_rng(106)

    def make_facade(rgb: tuple[int, int, int], shutter_rgb: tuple[int, int, int]) -> Image.Image:
        w, h = 256, 256  # represents ~8m wide x 8m tall (~2.5 floors)
        base = np.zeros((h, w, 3), dtype=np.float32)
        base[:] = rgb
        # Subtle warm stucco grain
        noise = rng.normal(0, 6.0, (h, w, 1)).astype(np.float32)
        base = np.clip(base + noise, 0, 255)
        # Floor cornice bands
        for y0 in (0, 128):
            base[y0:y0 + 7, :, :] = np.clip(base[y0:y0 + 7, :, :] * 0.86, 0, 255)
            base[y0 + 7:y0 + 11, :, :] = np.clip(base[y0 + 7:y0 + 11, :, :] * 1.07, 0, 255)
        # 2 floors x 3 classic Niçois tall windows with shutters
        for fy in (26, 154):
            for fx in (22, 108, 194):
                # Shutters left & right
                base[fy:fy + 72, fx - 12:fx, :] = shutter_rgb
                base[fy:fy + 72, fx + 34:fx + 46, :] = shutter_rgb
                # Dark glass window recess
                base[fy:fy + 72, fx:fx + 34, :] = (36, 46, 56)
                # Window frame mullion
                base[fy:fy + 72, fx + 15:fx + 19, :] = (210, 205, 195)
                base[fy + 28:fy + 32, fx:fx + 34, :] = (210, 205, 195)
                # Stone sill
                base[fy + 72:fy + 78, fx - 4:fx + 38, :] = (205, 198, 185)
        return Image.fromarray(base.astype(np.uint8), mode="RGB")

    def make_roof(rgb: tuple[int, int, int]) -> Image.Image:
        w, h = 128, 128
        yy, xx = np.meshgrid(np.arange(h), np.arange(w), indexing="ij")
        wave = 0.88 + 0.14 * np.sin(xx * (2 * math.pi / 12.0)) + 0.08 * np.sin(yy * (2 * math.pi / 18.0))
        noise = rng.normal(0, 7.0, (h, w, 1))
        arr = np.clip(np.array(rgb, dtype=np.float32) * wave[..., None] + noise, 0, 255).astype(np.uint8)
        return Image.fromarray(arr, mode="RGB")

    def make_solid_noise(rgb: tuple[int, int, int], jitter: float = 14.0) -> Image.Image:
        w, h = 64, 64
        arr = np.clip(np.array(rgb, dtype=np.float32) + rng.normal(0, jitter, (h, w, 3)), 0, 255).astype(np.uint8)
        return Image.fromarray(arr, mode="RGB")

    specs = [
        ("nice_wall_ochre",      make_facade((212, 162, 92),  (88, 118, 96)),  0.86),
        ("nice_wall_terracotta", make_facade((198, 112, 82),  (74, 108, 112)), 0.86),
        ("nice_wall_cream",      make_facade((218, 204, 178), (92, 118, 126)), 0.85),
        ("nice_wall_pastel",     make_facade((216, 168, 148), (112, 134, 112)), 0.86),
        ("nice_wall_stone",      make_facade((188, 180, 166), (82, 98, 108)),  0.88),
        ("nice_roof_tile_warm",  make_roof((166, 76, 48)),    0.82),
        ("nice_roof_tile_aged",  make_roof((142, 86, 58)),    0.84),
        ("nice_roof_slate",      make_roof((92, 98, 108)),    0.80),
        ("tree_trunk",           make_solid_noise((86, 62, 44), 10.0), 0.92),
        ("tree_canopy",          make_solid_noise((46, 86, 42), 18.0), 0.88),
    ]
    tasks = []
    mat_defs: dict[str, dict] = {}
    for name, img, rough in specs:
        dds = f"pal_{name}.dds"
        tasks.append((img, tex_dir / dds, "BC7_UNORM_SRGB"))
        mat_defs[name] = {
            "name": name,
            "base_color_uri": f"textures/{dds}",
            "roughness": rough,
            "metallic": 0.0,
        }
    encode_dds_batch(tasks, workers=8)
    print(f"Generated {len(tasks)} Mediterranean palette BC7 DDS textures!", flush=True)
    return mat_defs


def build_lidar_buildings_and_colliders(frame: NiceFrame, mosaic: dict, mat_defs: dict[str, dict]) -> tuple[list[str], list[str]]:
    """Build:
    1) Clean BD TOPO building wall colliders (invisible collision boxes/prisms so cars don't clip into buildings)
    2) Standalone LiDAR-MNS-fitted Mediterranean 3D buildings (authentic Nice ochre/terracotta/cream facades & roofs)
    """
    e_min = float(mosaic["e_min"])
    n_min = float(mosaic["n_min"])
    step = float(mosaic["step"])
    mnt = mosaic["mnt"]
    mns = mosaic["mns"]
    ny, nx = mnt.shape

    def sample_z(arr: np.ndarray, e: np.ndarray, n: np.ndarray) -> np.ndarray:
        ix = np.clip(np.round((e - e_min) / step).astype(np.int32), 0, nx - 1)
        iy = np.clip(np.round((n - n_min) / step).astype(np.int32), 0, ny - 1)
        return arr[iy, ix]

    WALL_NAMES = ["nice_wall_ochre", "nice_wall_terracotta", "nice_wall_cream", "nice_wall_pastel", "nice_wall_stone"]
    ROOF_NAMES = ["nice_roof_tile_warm", "nice_roof_tile_aged", "nice_roof_slate"]

    bldg_fc = json.loads((IGN_CACHE / "bdtopo_buildings.geojson").read_text(encoding="utf-8"))
    feats = bldg_fc.get("features", [])
    print(f"Processing {len(feats)} IGN BD TOPO buildings with LiDAR HD MNS heights...", flush=True)

    # Bin buildings into 500m cells
    cell_size = 500.0
    cell_visual: dict[str, dict[str, tuple[list, list, list, list]]] = {}
    cell_collider: dict[str, tuple[list, list]] = {}

    def ensure_bucket(cell_tag: str, mat_name: str):
        d = cell_visual.setdefault(cell_tag, {})
        if mat_name not in d:
            d[mat_name] = ([], [], [], [])  # pos, nrm, uv, tris
        return d[mat_name]

    count_built = 0
    for idx, feat in enumerate(feats):
        geom = feat.get("geometry")
        if not geom:
            continue
        p = feat.get("properties", {})
        gtype = geom["type"]
        polys = [geom["coordinates"]] if gtype == "Polygon" else (geom["coordinates"] if gtype == "MultiPolygon" else [])
        for poly_coords in polys:
            if not poly_coords or not poly_coords[0] or len(poly_coords[0]) < 4:
                continue
            ring93 = np.asarray(poly_coords[0], dtype=np.float64)
            e, n, _ = frame.l93_to_enu(ring93[:, 0], ring93[:, 1], 0.0)
            ce, cn = float(e[:-1].mean()), float(n[:-1].mean())
            if not (CORE_E_MIN <= ce <= CORE_E_MAX and CORE_N_MIN <= cn <= CORE_N_MAX):
                continue

            # Simplify footprint slightly & ensure CCW in (E, N)
            try:
                sp = Polygon(zip(e, n)).simplify(0.25, preserve_topology=True)
                if sp.is_empty or sp.area < 8.0:
                    continue
                if sp.geom_type == "MultiPolygon":
                    sp = max(sp.geoms, key=lambda g: g.area)
                coords = np.asarray(sp.exterior.coords, dtype=np.float64)[:-1]
                if len(coords) < 3:
                    continue
            except Exception:
                continue

            # Ensure CCW in (E, N) so outward wall normals point outside
            signed_area = 0.5 * np.sum(coords[:, 0] * np.roll(coords[:, 1], -1) - np.roll(coords[:, 0], -1) * coords[:, 1])
            if signed_area < 0:
                coords = coords[::-1]

            re, rn = coords[:, 0], coords[:, 1]
            # Ground base from IGN LiDAR MNT (sink 1.5m below lowest corner so buildings never float on slopes!)
            z_ground = float(sample_z(mnt, re, rn).min())
            if z_ground < -1.0:
                continue
            z_base = z_ground - 1.5

            # Roof eave & ridge height from IGN LiDAR MNS + BD TOPO attributes
            z_mns_edge = float(np.percentile(sample_z(mns, re, rn), 70))
            z_mns_center = float(sample_z(mns, np.array([ce]), np.array([cn]))[0])
            bd_h = float(p.get("hauteur") or 0.0)
            z_eave = max(z_ground + max(bd_h, 3.5), z_mns_edge)
            # Clamp unreasonable MNS spikes (e.g. cranes/trees overhanging)
            if bd_h > 2.0:
                z_eave = min(z_eave, z_ground + bd_h + 6.0)
            z_ridge = max(z_eave + 1.2, min(z_mns_center, z_eave + 5.0))

            c_e0 = math.floor((ce - CORE_E_MIN) / cell_size) * cell_size + CORE_E_MIN
            c_n0 = math.floor((cn - CORE_N_MIN) / cell_size) * cell_size + CORE_N_MIN
            cell_tag = f"e{int(c_e0):+05d}_n{int(c_n0):+05d}"

            wall_mat = WALL_NAMES[idx % len(WALL_NAMES)]
            roof_mat = ROOF_NAMES[idx % len(ROOF_NAMES)]
            # Historic/old town buildings skew warmer terracotta
            if 50.0 <= ce <= 550.0 and -150.0 <= cn <= 300.0:
                wall_mat = WALL_NAMES[idx % 4]
                roof_mat = ROOF_NAMES[idx % 2]

            # Build outward walls in glTF right-handed (+E, +U, -N)
            m_len = len(coords)
            w_pos, w_nrm, w_uv, w_tris = ensure_bucket(cell_tag, wall_mat)
            col_pos, col_tris = cell_collider.setdefault(cell_tag, ([], []))

            v_base = sum(len(a) for a in w_pos)
            c_base = sum(len(a) for a in col_pos)
            wall_verts = []
            wall_nrms = []
            wall_uvs = []
            wall_idx = []
            col_verts = []
            col_idx = []
            wall_h = max(0.5, z_eave - z_base)
            for k in range(m_len):
                e0_v, n0_v = re[k], rn[k]
                e1_v, n1_v = re[(k + 1) % m_len], rn[(k + 1) % m_len]
                de, dn = e1_v - e0_v, n1_v - n0_v
                seg_l = math.hypot(de, dn)
                if seg_l < 1e-4:
                    continue
                nx_v, nz_v = dn / seg_l, de / seg_l
                o = len(wall_verts)
                wall_verts.extend([
                    [e0_v, z_base, -n0_v],
                    [e1_v, z_base, -n1_v],
                    [e1_v, z_eave, -n1_v],
                    [e0_v, z_eave, -n0_v],
                ])
                wall_nrms.extend([[nx_v, 0.0, nz_v]] * 4)
                u_rep = seg_l / 8.0
                v_rep = wall_h / 7.5
                wall_uvs.extend([[0.0, v_rep], [u_rep, v_rep], [u_rep, 0.0], [0.0, 0.0]])
                wall_idx.extend([[v_base + o, v_base + o + 1, v_base + o + 2],
                                 [v_base + o, v_base + o + 2, v_base + o + 3]])
                co = len(col_verts)
                col_verts.extend([
                    [e0_v, z_base, -n0_v],
                    [e1_v, z_base, -n1_v],
                    [e1_v, z_eave, -n1_v],
                    [e0_v, z_eave, -n0_v],
                ])
                col_idx.extend([[c_base + co, c_base + co + 1, c_base + co + 2],
                                [c_base + co, c_base + co + 2, c_base + co + 3]])

            if wall_verts:
                w_pos.append(np.asarray(wall_verts, dtype=np.float32))
                w_nrm.append(np.asarray(wall_nrms, dtype=np.float32))
                w_uv.append(np.asarray(wall_uvs, dtype=np.float32))
                w_tris.append(np.asarray(wall_idx, dtype=np.uint32))
                col_pos.append(np.asarray(col_verts, dtype=np.float32))
                col_tris.append(np.asarray(col_idx, dtype=np.uint32))

            # Build pitched hip roof to centroid at z_ridge
            r_pos, r_nrm, r_uv, r_tris = ensure_bucket(cell_tag, roof_mat)
            rb = sum(len(a) for a in r_pos)
            roof_verts = []
            roof_nrms = []
            roof_uvs = []
            roof_idx = []
            apex = np.array([ce, z_ridge, -cn], dtype=np.float64)
            for k in range(m_len):
                a_v = np.array([re[k], z_eave, -rn[k]], dtype=np.float64)
                b_v = np.array([re[(k + 1) % m_len], z_eave, -rn[(k + 1) % m_len]], dtype=np.float64)
                fn = np.cross(b_v - a_v, apex - a_v)
                fl = float(np.linalg.norm(fn))
                if fl < 1e-6:
                    continue
                fn /= fl
                o = len(roof_verts)
                roof_verts.extend([a_v, b_v, apex])
                roof_nrms.extend([fn, fn, fn])
                roof_uvs.extend([
                    [a_v[0] / 4.0, a_v[2] / 4.0],
                    [b_v[0] / 4.0, b_v[2] / 4.0],
                    [apex[0] / 4.0, apex[2] / 4.0],
                ])
                roof_idx.append([rb + o, rb + o + 1, rb + o + 2])
            if roof_verts:
                r_pos.append(np.asarray(roof_verts, dtype=np.float32))
                r_nrm.append(np.asarray(roof_nrms, dtype=np.float32))
                r_uv.append(np.asarray(roof_uvs, dtype=np.float32))
                r_tris.append(np.asarray(roof_idx, dtype=np.uint32))
            count_built += 1

    lidar_dir = WORLD_OUT_DIR / "Lidar"
    col_dir = WORLD_OUT_DIR / "Colliders"
    vis_paths: list[str] = []
    col_paths: list[str] = []

    for cell_tag, buckets in sorted(cell_visual.items()):
        prims = []
        for mat_name, (plist, nlist, ulist, tlist) in buckets.items():
            if not plist:
                continue
            prims.append({
                "pos": np.concatenate(plist, axis=0),
                "nrm": np.concatenate(nlist, axis=0),
                "uv": np.concatenate(ulist, axis=0),
                "tris": np.concatenate(tlist, axis=0),
                "material": mat_defs[mat_name],
            })
        if prims:
            out_p = lidar_dir / f"buildings_{cell_tag}.gltf"
            write_fox_gltf(out_p, f"nice_lidar_buildings_{cell_tag}", prims)
            vis_paths.append(f"Assets/Worlds/Nice/Lidar/buildings_{cell_tag}.gltf")

    for cell_tag, (plist, tlist) in sorted(cell_collider.items()):
        if not plist:
            continue
        out_p = col_dir / f"buildings_{cell_tag}.gltf"
        write_fox_gltf(out_p, f"nice_bldg_collider_{cell_tag}", [{
            "pos": np.concatenate(plist, axis=0),
            "tris": np.concatenate(tlist, axis=0),
            "material": {"name": "bldg_collider", "base_color_factor": [0.5, 0.5, 0.5, 1.0], "roughness": 0.9, "surface": "rock"},
        }])
        col_paths.append(f"Assets/Worlds/Nice/Colliders/buildings_{cell_tag}.gltf")

    print(f"Built {count_built} LiDAR-fitted BD TOPO buildings across {len(vis_paths)} visual & {len(col_paths)} collider cells!", flush=True)
    return vis_paths, col_paths


def build_lidar_trees_from_copc(frame: NiceFrame, mosaic: dict, mat_defs: dict[str, dict]) -> str | None:
    """Extract real tree positions & canopy heights from IGN LiDAR HD classified COPC LAZ (Class 5 = High Vegetation)."""
    import laspy

    copc_files = sorted((IGN_CACHE / "copc").glob("*.copc.laz"))
    if not copc_files:
        print("No COPC LAZ files found yet; skipping LiDAR tree extraction.", flush=True)
        return None

    e_min = float(mosaic["e_min"])
    n_min = float(mosaic["n_min"])
    step = float(mosaic["step"])
    mnt = mosaic["mnt"]
    ny, nx = mnt.shape

    # Accumulate maximum High-Vegetation (class 5) canopy height on a 2m grid
    c_step = 2.0
    gw = int(round((CORE_E_MAX - CORE_E_MIN) / c_step))
    gh = int(round((CORE_N_MAX - CORE_N_MIN) / c_step))
    canopy_top = np.full((gh, gw), -1e9, dtype=np.float32)

    total_veg_pts = 0
    for p in copc_files:
        print(f"  Reading Class 5 vegetation from {p.name}...", flush=True)
        with laspy.open(p) as fh:
            for chunk in fh.chunk_iterator(2_000_000):
                cls = np.asarray(chunk.classification)
                mask = cls == 5  # ASPRS Class 5 = High Vegetation
                if not np.any(mask):
                    continue
                x = np.asarray(chunk.x[mask], dtype=np.float64)
                y = np.asarray(chunk.y[mask], dtype=np.float64)
                z = np.asarray(chunk.z[mask], dtype=np.float32)
                # Subsample lightly if gigantic (still >4 pts/m^2!)
                if len(x) > 500_000:
                    x, y, z = x[::2], y[::2], z[::2]
                e, n, _ = frame.l93_to_enu(x, y, 0.0)
                in_box = (e >= CORE_E_MIN) & (e < CORE_E_MAX) & (n >= CORE_N_MIN) & (n < CORE_N_MAX)
                if not np.any(in_box):
                    continue
                e, n, z = e[in_box], n[in_box], z[in_box]
                ix = np.clip(((e - CORE_E_MIN) / c_step).astype(np.int32), 0, gw - 1)
                iy = np.clip(((n - CORE_N_MIN) / c_step).astype(np.int32), 0, gh - 1)
                np.maximum.at(canopy_top, (iy, ix), z)
                total_veg_pts += len(e)

    print(f"  Processed {total_veg_pts:,d} LiDAR Class 5 vegetation points.", flush=True)

    # Local canopy maxima (separated by >= 8 m = 4 grid cells)
    local_max = maximum_filter(canopy_top, size=5)
    is_peak = (canopy_top == local_max) & (canopy_top > -100.0)
    py_idx, px_idx = np.nonzero(is_peak)

    tr_pos, tr_tris = [], []
    cr_pos, cr_tris = [], []
    tree_count = 0

    # Unit low-poly trunk (6-sided cylinder) and canopy (icosahedron-like Mediterranean umbrella pine/palm crown)
    ang = np.linspace(0, 2 * math.pi, 7)[:-1]
    c_a, s_a = np.cos(ang), np.sin(ang)

    for iy, ix in zip(py_idx.tolist(), px_idx.tolist()):
        e = CORE_E_MIN + (ix + 0.5) * c_step
        n = CORE_N_MIN + (iy + 0.5) * c_step
        mix = int(np.clip(round((e - e_min) / step), 0, nx - 1))
        miy = int(np.clip(round((n - n_min) / step), 0, ny - 1))
        zg = float(mnt[miy, mix])
        zt = float(canopy_top[iy, ix])
        h = zt - zg
        if zg < 0.5 or h < 3.5 or h > 28.0:
            continue

        # Trunk
        tb = sum(len(a) for a in tr_pos)
        r_bot, r_top = 0.28, 0.16
        z_crown_bot = zg + h * 0.58
        verts = []
        for k in range(6):
            verts.append([e + r_bot * c_a[k], zg - 0.3, -(n + r_bot * s_a[k])])
            verts.append([e + r_top * c_a[k], z_crown_bot, -(n + r_top * s_a[k])])
        tris = []
        for k in range(6):
            k2 = (k + 1) % 6
            b0, t0 = tb + 2 * k, tb + 2 * k + 1
            b1, t1 = tb + 2 * k2, tb + 2 * k2 + 1
            tris.append([b0, b1, t1])
            tris.append([b0, t1, t0])
        tr_pos.append(np.asarray(verts, dtype=np.float32))
        tr_tris.append(np.asarray(tris, dtype=np.uint32))

        # Umbrella crown (flattened double-cone/octahedron Mediterranean pine/palm)
        cb = sum(len(a) for a in cr_pos)
        rad = min(max(h * 0.32, 1.8), 5.5)
        z_mid = zg + h * 0.78
        cverts = [[e, z_crown_bot - 0.4, -n]]
        for k in range(6):
            cverts.append([e + rad * c_a[k], z_mid, -(n + rad * s_a[k])])
        cverts.append([e, zt, -n])
        ctris = []
        for k in range(6):
            k2 = (k + 1) % 6
            # bottom fan
            ctris.append([cb, cb + 1 + k2, cb + 1 + k])
            # top fan
            ctris.append([cb + 7, cb + 1 + k, cb + 1 + k2])
        cr_pos.append(np.asarray(cverts, dtype=np.float32))
        cr_tris.append(np.asarray(ctris, dtype=np.uint32))
        tree_count += 1

    if tree_count == 0:
        return None

    tr_all = np.concatenate(tr_pos, axis=0)
    cr_all = np.concatenate(cr_pos, axis=0)
    out_path = WORLD_OUT_DIR / "Lidar" / "trees_lidar.gltf"
    write_fox_gltf(out_path, "nice_lidar_trees", [
        {
            "pos": tr_all,
            "uv": np.stack([tr_all[:, 0] * 0.5, tr_all[:, 1] * 0.5], axis=-1).astype(np.float32),
            "tris": np.concatenate(tr_tris, axis=0),
            "material": mat_defs["tree_trunk"],
        },
        {
            "pos": cr_all,
            "uv": np.stack([cr_all[:, 0] * 0.25, cr_all[:, 2] * 0.25], axis=-1).astype(np.float32),
            "tris": np.concatenate(cr_tris, axis=0),
            "material": mat_defs["tree_canopy"],
        },
    ])
    print(f"Extracted {tree_count:,d} real Nice trees from IGN LiDAR HD COPC -> {out_path.name}", flush=True)
    return "Assets/Worlds/Nice/Lidar/trees_lidar.gltf"


def build_mediterranean_water_normal() -> str:
    """Generate a seamless tileable Mediterranean Sea wave normal map (BC5_UNORM DDS)."""
    res = 512
    y, x = np.meshgrid(np.linspace(0, 2 * math.pi, res, endpoint=False),
                       np.linspace(0, 2 * math.pi, res, endpoint=False), indexing="ij")
    # Multi-directional gentle Riviera swell + ripples (periodic on [0, 2pi])
    rng = np.random.default_rng(42)
    h = np.zeros((res, res), dtype=np.float64)
    for _ in range(28):
        kx = int(rng.integers(-14, 15))
        ky = int(rng.integers(-14, 15))
        if kx == 0 and ky == 0:
            continue
        k = math.hypot(kx, ky)
        amp = 0.08 / (k ** 1.35)
        phase = float(rng.uniform(0, 2 * math.pi))
        h += amp * np.sin(kx * x + ky * y + phase)

    dx = np.roll(h, -1, axis=1) - np.roll(h, 1, axis=1)
    dy = np.roll(h, -1, axis=0) - np.roll(h, 1, axis=0)
    strength = 6.0
    nx_a = -dx * strength
    ny_a = -dy * strength
    nz_a = np.ones_like(h)
    inv_l = 1.0 / np.sqrt(nx_a * nx_a + ny_a * ny_a + nz_a * nz_a)
    r = np.clip((nx_a * inv_l * 0.5 + 0.5) * 255.0, 0, 255).astype(np.uint8)
    g = np.clip((ny_a * inv_l * 0.5 + 0.5) * 255.0, 0, 255).astype(np.uint8)
    b = np.clip((nz_a * inv_l * 0.5 + 0.5) * 255.0, 0, 255).astype(np.uint8)
    img = Image.fromarray(np.stack([r, g, b], axis=-1), mode="RGB")

    out_dds = WORLD_OUT_DIR / "Water" / "mediterranean_normal.dds"
    encode_dds_batch([(img, out_dds, "BC5_UNORM")], workers=1)
    print(f"Generated {out_dds.name}", flush=True)
    return "Assets/Worlds/Nice/Water/mediterranean_normal.dds"


def main() -> None:
    frame = NiceFrame()
    if MOSAIC_CACHE.exists() and "--rebuild-mosaic" not in sys.argv:
        print(f"Loading cached IGN ENU mosaic from {MOSAIC_CACHE}...", flush=True)
        mosaic = dict(np.load(MOSAIC_CACHE))
    else:
        mosaic = build_enu_mosaic(frame, step=1.0)

    write_surfaces_json()
    mat_defs = build_mediterranean_palette_textures()
    cells = build_colliders_and_lidar_terrain(frame, mosaic)
    bldg_vis, bldg_col = build_lidar_buildings_and_colliders(frame, mosaic, mat_defs)
    trees_rel = build_lidar_trees_from_copc(frame, mosaic, mat_defs)
    water_nrm = build_mediterranean_water_normal()

    manifest = {
        "cells": cells,
        "lidar_buildings": bldg_vis,
        "building_colliders": bldg_col,
        "lidar_trees": trees_rel,
        "water_normal": water_nrm,
    }
    (WORLD_OUT_DIR / "ign_manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print("IGN LiDAR HD Nice build complete!", flush=True)


if __name__ == "__main__":
    main()
