"""Shared geospatial math, DDS texture encoding, and FoxEngine glTF 2.0 writers.

Coordinate convention:
- Local ENU frame centered at Nice (LAT0=43.6960, LON0=7.2735), U=0 at IGN69 sea level.
- FoxEngine world space (left-handed): (+E, +U, +N).
- glTF 2.0 files written for FoxEngine (right-handed): (+E, +U, -N) with CCW winding;
  Engine/src/Renderer/GltfImport.cpp mirrors Z and flips winding on import, landing
  at exact (+E, +U, +N) with outward-facing front faces.
"""

from __future__ import annotations

import json
import math
import os
import shutil
import subprocess
import tempfile
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

import numpy as np
from PIL import Image
from pyproj import Transformer

REPO_ROOT = Path(__file__).resolve().parents[3]
TEXCONV = REPO_ROOT / "Tools" / "texconv.exe"
PROJECT_ROOT = REPO_ROOT / "Projects" / "Showcase"
CACHE_ROOT = REPO_ROOT / "Cache" / "Geo" / "Nice"
WORLD_OUT_DIR = PROJECT_ROOT / "Assets" / "Worlds" / "Nice"

# Nice, France origin (between Place Massena, Vieux-Nice, Castle Hill, Quai des Etats-Unis)
LAT0 = 43.6960
LON0 = 7.2735

# High-detail core bounds in local ENU meters (2.5 km E-W x 1.75 km N-S)
CORE_E_MIN, CORE_E_MAX = -1250.0, 1250.0
CORE_N_MIN, CORE_N_MAX = -600.0, 1150.0

# Medium-LOD Riviera backdrop bounds (Mont Boron, Cimiez hills, Baie des Anges sweep)
BACKDROP_E_MIN, BACKDROP_E_MAX = -3200.0, 3200.0
BACKDROP_N_MIN, BACKDROP_N_MAX = -1200.0, 3000.0

# Approximate WGS84 ellipsoidal height of IGN69 mean sea level in Nice (refined empirically against IGN MNT)
NICE_GEOID_UNDULATION_APPROX = 48.5


def load_env_key(name: str = "GOOGLE_MAPS_API_KEY") -> str:
    val = os.environ.get(name, "").strip()
    if val:
        return val
    env_path = REPO_ROOT / ".env.local"
    if env_path.exists():
        for line in env_path.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            if k.strip() == name:
                return v.strip().strip('"').strip("'")
    raise RuntimeError(f"Missing {name} in environment or {env_path}")


class NiceFrame:
    """Exact double-precision conversions between WGS84, ECEF, Lambert-93, and Local ENU."""

    def __init__(self, lat0: float = LAT0, lon0: float = LON0, h0_ellip: float = NICE_GEOID_UNDULATION_APPROX):
        self.lat0 = lat0
        self.lon0 = lon0
        self.h0_ellip = h0_ellip

        self._wgs_to_ecef = Transformer.from_crs("EPSG:4979", "EPSG:4978", always_xy=True)
        self._ecef_to_wgs = Transformer.from_crs("EPSG:4978", "EPSG:4979", always_xy=True)
        self._l93_to_wgs = Transformer.from_crs("EPSG:2154", "EPSG:4326", always_xy=True)
        self._wgs_to_l93 = Transformer.from_crs("EPSG:4326", "EPSG:2154", always_xy=True)

        x0, y0, z0 = self._wgs_to_ecef.transform(lon0, lat0, h0_ellip)
        self.ecef0 = np.array([x0, y0, z0], dtype=np.float64)

        lat_r = math.radians(lat0)
        lon_r = math.radians(lon0)
        slat, clat = math.sin(lat_r), math.cos(lat_r)
        slon, clon = math.sin(lon_r), math.cos(lon_r)

        # Rows are unit vectors E, N, U in ECEF
        self.R_ecef_to_enu = np.array([
            [-slon,         clon,        0.0],
            [-slat * clon, -slat * slon, clat],
            [ clat * clon,  clat * slon, slat],
        ], dtype=np.float64)
        self.R_enu_to_ecef = self.R_ecef_to_enu.T

        self.x93_0, self.y93_0 = self._wgs_to_l93.transform(lon0, lat0)

    def ecef_to_enu(self, xyz_ecef: np.ndarray) -> np.ndarray:
        """Transform (..., 3) ECEF -> (..., 3) local (E, N, U) where U=0 at h0_ellip."""
        d = np.asarray(xyz_ecef, dtype=np.float64) - self.ecef0
        return d @ self.R_ecef_to_enu.T

    def enu_to_ecef(self, enu: np.ndarray) -> np.ndarray:
        """Transform (..., 3) local (E, N, U) -> (..., 3) ECEF."""
        return np.asarray(enu, dtype=np.float64) @ self.R_enu_to_ecef.T + self.ecef0

    def l93_to_enu(self, x93: np.ndarray, y93: np.ndarray, z_ign69: np.ndarray | float = 0.0) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
        """Transform Lambert-93 (EPSG:2154) + IGN69 altitude -> exact local (E, N, U) in meters.

        Uses WGS84/ECEF projection horizontally so Lambert-93 meridian convergence (~2.9 deg
        in Nice) and scale factor are eliminated cleanly, while preserving orthometric height U=z_ign69.
        """
        lon, lat = self._l93_to_wgs.transform(x93, y93)
        lon_a, lat_a = np.asarray(lon, dtype=np.float64), np.asarray(lat, dtype=np.float64)
        h_ellip = np.broadcast_to(np.asarray(z_ign69, dtype=np.float64) + self.h0_ellip, lon_a.shape)
        ex, ey, ez = self._wgs_to_ecef.transform(lon_a, lat_a, h_ellip)
        ecef = np.stack([ex, ey, ez], axis=-1)
        enu = self.ecef_to_enu(ecef)
        # Preserve exact IGN69 orthometric height (removes tiny Earth-curvature sag only if desired;
        # over 1.25 km, curvature sag is ~0.12 m, keeping ECEF-curved U matches Google 3D Tiles!)
        return enu[..., 0], enu[..., 1], enu[..., 2]

    def enu_to_l93(self, e: np.ndarray, n: np.ndarray, u: np.ndarray | float = 0.0) -> tuple[np.ndarray, np.ndarray]:
        """Transform local (E, N, U) -> Lambert-93 (x93, y93)."""
        e_arr, n_arr = np.broadcast_arrays(np.asarray(e, dtype=np.float64), np.asarray(n, dtype=np.float64))
        u_arr = np.broadcast_to(np.asarray(u, dtype=np.float64), e_arr.shape)
        ecef = self.enu_to_ecef(np.stack([e_arr, n_arr, u_arr], axis=-1))
        lon, lat, _ = self._ecef_to_wgs.transform(ecef[..., 0], ecef[..., 1], ecef[..., 2])
        return self._wgs_to_l93.transform(lon, lat)

    def wgs_to_enu(self, lon: float, lat: float, z_ign69: float = 0.0) -> tuple[float, float, float]:
        ex, ey, ez = self._wgs_to_ecef.transform(lon, lat, z_ign69 + self.h0_ellip)
        enu = self.ecef_to_enu(np.array([ex, ey, ez], dtype=np.float64))
        return float(enu[0]), float(enu[1]), float(enu[2])


def encode_dds_batch(tasks: list[tuple[Image.Image | Path, Path, str]], workers: int = 8) -> None:
    """Compress PIL Images or image files to mipmapped DDS via Tools/texconv.exe in parallel.

    tasks: list of (source_image_or_path, out_dds_path, dxgi_format)
    dxgi_format e.g. 'BC7_UNORM_SRGB', 'BC7_UNORM', 'BC5_UNORM', 'BC1_UNORM_SRGB'.
    """
    if not TEXCONV.exists():
        raise FileNotFoundError(f"texconv.exe not found at {TEXCONV}")
    pending = [(src, Path(out), fmt) for src, out, fmt in tasks]
    if not pending:
        return

    CACHE_ROOT.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="fox_texconv_", dir=CACHE_ROOT) as tmp:
        tmp_dir = Path(tmp)

        def _one(idx: int, src: Image.Image | Path, out: Path, fmt: str) -> None:
            out.parent.mkdir(parents=True, exist_ok=True)
            if isinstance(src, Image.Image):
                w, h = src.size
                # Ensure dimensions are multiples of 4 for BC compression
                nw = max(4, (w + 3) // 4 * 4)
                nh = max(4, (h + 3) // 4 * 4)
                img = src.resize((nw, nh), Image.Resampling.LANCZOS) if (nw, nh) != (w, h) else src
                if img.mode not in ("RGB", "RGBA"):
                    img = img.convert("RGBA")
                in_path = tmp_dir / f"t_{idx}.png"
                img.save(in_path, compress_level=1)
            else:
                in_path = Path(src)

            cmd = [
                str(TEXCONV),
                "-nologo",
                "-y",
                "-f", fmt,
                "-m", "0",          # full mip chain
                "-o", str(tmp_dir),
                str(in_path),
            ]
            if fmt.endswith("_SRGB"):
                cmd.insert(-1, "-srgb")
            if fmt.startswith("BC7"):
                cmd.insert(-1, "-bc")
                cmd.insert(-1, "q")  # quick high-quality BC7 mode
            res = subprocess.run(cmd, capture_output=True, text=True)
            if res.returncode != 0:
                raise RuntimeError(f"texconv failed for {out.name}: {res.stdout}\n{res.stderr}")
            produced = tmp_dir / (in_path.stem + ".dds")
            if not produced.exists():
                raise RuntimeError(f"texconv did not produce {produced}")
            if out.exists():
                out.unlink()
            shutil.move(str(produced), str(out))

        with ThreadPoolExecutor(max_workers=workers) as pool:
            futs = [pool.submit(_one, i, src, out, fmt) for i, (src, out, fmt) in enumerate(pending)]
            for f in as_completed(futs):
                f.result()


def compute_smooth_normals(pos: np.ndarray, tris: np.ndarray) -> np.ndarray:
    """Area-weighted smooth vertex normals for right-handed CCW triangles."""
    pos64 = np.asarray(pos, dtype=np.float64)
    tris = np.asarray(tris, dtype=np.int64)
    v0 = pos64[tris[:, 0]]
    v1 = pos64[tris[:, 1]]
    v2 = pos64[tris[:, 2]]
    fn = np.cross(v1 - v0, v2 - v0)
    nrm = np.zeros_like(pos64)
    np.add.at(nrm, tris[:, 0], fn)
    np.add.at(nrm, tris[:, 1], fn)
    np.add.at(nrm, tris[:, 2], fn)
    lens = np.linalg.norm(nrm, axis=1, keepdims=True)
    nrm = np.where(lens > 1e-10, nrm / np.maximum(lens, 1e-10), np.array([0.0, 1.0, 0.0]))
    return nrm.astype(np.float32)


def write_fox_gltf(
    out_path: Path,
    mesh_name: str,
    primitives: list[dict],
    generator: str = "FoxEngine Geo Nice Importer",
) -> tuple[int, int]:
    """Write a clean uncompressed glTF 2.0 + .bin with MSFT_texture_dds and Fox extras.

    Each item in `primitives` is a dict:
      - pos: (N, 3) float32 in glTF right-handed (+E, +U, -N)
      - nrm: optional (N, 3) float32 (auto-computed if None)
      - uv: optional (N, 2) float32
      - tris: (M, 3) uint32 CCW indices
      - material: dict with:
          name, base_color_uri (relative DDS path) or base_color_factor [r,g,b,a],
          normal_uri (optional), roughness (float, default 0.88), metallic (float, default 0.0),
          alpha_mode ('OPAQUE'|'MASK'|'BLEND'), double_sided (bool),
          surface (optional FoxSurfaces name), unlit (bool, default False)
    """
    out_path = Path(out_path)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    bin_path = out_path.with_suffix(".bin")

    blob = bytearray()
    views: list[dict] = []
    accessors: list[dict] = []
    gl_prims: list[dict] = []
    materials: list[dict] = []
    textures: list[dict] = []
    images: list[dict] = []
    img_idx_map: dict[str, int] = {}
    mat_idx_map: dict[str, int] = {}
    extensions_used: list[str] = []
    extensions_req: list[str] = []

    def mark_ext(ext: str, required: bool = False) -> None:
        if ext not in extensions_used:
            extensions_used.append(ext)
        if required and ext not in extensions_req:
            extensions_req.append(ext)

    def add_view(raw: bytes, target: int) -> int:
        while len(blob) % 4:
            blob.append(0)
        views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(raw), "target": target})
        blob.extend(raw)
        return len(views) - 1

    def add_accessor(arr: np.ndarray, kind: str, comp: int, target: int, bounds: bool = False) -> int:
        view = add_view(np.ascontiguousarray(arr).tobytes(), target)
        acc = {"bufferView": view, "componentType": comp, "count": int(len(arr)), "type": kind}
        if bounds:
            acc["min"] = [float(x) for x in arr.min(axis=0)]
            acc["max"] = [float(x) for x in arr.max(axis=0)]
        accessors.append(acc)
        return len(accessors) - 1

    def get_texture(uri: str) -> dict:
        if uri not in img_idx_map:
            is_dds = uri.lower().endswith(".dds")
            mime = "image/vnd-ms.dds" if is_dds else ("image/png" if uri.lower().endswith(".png") else "image/jpeg")
            images.append({"uri": uri, "mimeType": mime})
            tex: dict = {"source": len(images) - 1}
            if is_dds:
                tex["extensions"] = {"MSFT_texture_dds": {"source": len(images) - 1}}
                mark_ext("MSFT_texture_dds", required=True)
            textures.append(tex)
            img_idx_map[uri] = len(textures) - 1
        return {"index": img_idx_map[uri]}

    def get_material(m: dict) -> int:
        mname = m["name"]
        if mname in mat_idx_map:
            return mat_idx_map[mname]
        pbr: dict = {
            "metallicFactor": float(m.get("metallic", 0.0)),
            "roughnessFactor": float(m.get("roughness", 0.88)),
        }
        if m.get("base_color_uri"):
            pbr["baseColorTexture"] = get_texture(m["base_color_uri"])
        if m.get("base_color_factor") is not None:
            pbr["baseColorFactor"] = [float(x) for x in m["base_color_factor"]]
        entry: dict = {
            "name": mname,
            "pbrMetallicRoughness": pbr,
            "alphaMode": m.get("alpha_mode", "OPAQUE"),
        }
        if m.get("normal_uri"):
            entry["normalTexture"] = get_texture(m["normal_uri"])
            if "normal_scale" in m:
                entry["normalTexture"]["scale"] = float(m["normal_scale"])
        if m.get("double_sided"):
            entry["doubleSided"] = True
        if m.get("unlit"):
            entry.setdefault("extensions", {})["KHR_materials_unlit"] = {}
            mark_ext("KHR_materials_unlit", required=False)
        fox: dict = {}
        if m.get("surface"):
            fox["surface"] = m["surface"]
        if fox:
            entry["extras"] = {"fox": fox}
        materials.append(entry)
        mat_idx_map[mname] = len(materials) - 1
        return mat_idx_map[mname]

    total_verts = 0
    total_tris = 0
    for prim in primitives:
        pos = np.asarray(prim["pos"], dtype="<f4")
        tris = np.asarray(prim["tris"], dtype="<u4").reshape(-1, 3)
        if len(pos) == 0 or len(tris) == 0:
            continue
        nrm = prim.get("nrm")
        if nrm is None:
            nrm = compute_smooth_normals(pos, tris)
        else:
            nrm = np.asarray(nrm, dtype="<f4")
        attrs = {
            "POSITION": add_accessor(pos, "VEC3", 5126, 34962, bounds=True),
            "NORMAL": add_accessor(nrm, "VEC3", 5126, 34962),
        }
        if prim.get("uv") is not None:
            uv = np.asarray(prim["uv"], dtype="<f4")
            attrs["TEXCOORD_0"] = add_accessor(uv, "VEC2", 5126, 34962)
        idx_acc = add_accessor(tris.reshape(-1), "SCALAR", 5125, 34963)
        gl_prims.append({
            "attributes": attrs,
            "indices": idx_acc,
            "material": get_material(prim["material"]),
        })
        total_verts += len(pos)
        total_tris += len(tris)

    doc: dict = {
        "asset": {"version": "2.0", "generator": generator},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"name": mesh_name, "mesh": 0}],
        "meshes": [{"name": mesh_name, "primitives": gl_prims}],
        "materials": materials,
        "buffers": [{"uri": bin_path.name, "byteLength": len(blob)}],
        "bufferViews": views,
        "accessors": accessors,
    }
    if textures:
        doc["textures"] = textures
    if images:
        doc["images"] = images
    if extensions_used:
        doc["extensionsUsed"] = extensions_used
    if extensions_req:
        doc["extensionsRequired"] = extensions_req

    bin_path.write_bytes(bytes(blob))
    out_path.write_text(json.dumps(doc, indent=1), encoding="utf-8")
    return total_verts, total_tris
