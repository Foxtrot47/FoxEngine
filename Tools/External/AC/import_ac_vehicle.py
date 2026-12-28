"""Import an Assetto Corsa car (KN5 + skin) as FoxEngine vehicle visuals.

Usage:
    python Tools/External/AC/import_ac_vehicle.py <car_dir> [--skin NAME]
        [--kn5 FILE] [--out DIR] [--max-texture-size N]

<car_dir> is an Assetto Corsa car directory (containing <car>.kn5, skins/,
optional collider.kn5 and data.acd).

Outputs (under --out):
    body.gltf/.bin                   chassis, bodywork, aero, cockpit, glass
    wheel_{fl,fr,rl,rr}.gltf/.bin    tire, rim and wheel cover; spin with wheel
    spindle_{fl,fr,rl,rr}.gltf/.bin  upright, brake duct/caliper; steers, no spin
    steering_wheel.gltf/.bin         steering wheel centered at STEER_HR pivot
    textures/*.dds                   BC-compressed, full mip chains
    layout.json                      wheel centers/radii, body bounds, hull

Frames:
    AC KN5:  right-handed, Y up, +X left, +Z forward, Y=0 on the ground plane.
    glTF:    right-handed, Y up, +X right, -Z forward (180 deg Y rotation: (-x, y, -z)),
             origin on the ground plane midway between the axles.
    Engine:  left-handed (Assimp ConvertToLeftHanded negates Z): +X right, +Y up, +Z forward.
             layout.json uses Engine space.
"""

import argparse
import json
import re
import sys
from pathlib import Path

import numpy as np

from ac_assets import (REPO_ROOT, AcTextureStore, Kn5, Material, Primitive,
                       TextureSlot, TextureWriter, material_slug, rounded,
                       write_gltf)

sys.path.insert(0, str(REPO_ROOT / "Tools" / "External" / "LMU"))
from lmu_assets import DXGI_TEXCONV, dds_info  # noqa: E402
from lmu_cockpit import components as tri_components, fit_plane  # noqa: E402

WHEELS = ("fl", "fr", "rl", "rr")
KN5_TO_GLTF = np.array([-1.0, 1.0, -1.0], dtype=np.float64)
GLTF_TO_ENGINE = np.array([1.0, 1.0, -1.0], dtype=np.float64)
GLASS_TINT_SCALE = 0.25

SKIP_NODES = re.compile(
    r"^(COCKPIT_LR|RIM_BLUR_|HALO_GLASS$|GLASS_SWITCH$|DAMAGE_GLASS"
    r"|CINTURE_ON$"  # belts around a driver
    r"|DOWNFORCE_LDF_EP$|FW_LOW_CAP$)",  # low-downforce bodywork, modelled over the high-downforce parts
    re.I,
)
SKIP_MATERIALS = {
    "PBR_Glass",  # CSP damage glass overlay
}

WHEEL_NODES = {
    "WHEEL_LF": "fl",
    "WHEEL_RF": "fr",
    "WHEEL_LR": "rl",
    "WHEEL_RR": "rr",
}
SPINDLE_NODES = {
    "HUB_LF": "fl",
    "HUB_RF": "fr",
    "SUSP_LR_MESH": "rl",
    "SUSP_RR_MESH": "rr",
}
STEERING_WHEEL_NODES = {"STEER_HR"}


# --------------------------------------------------------------------------- material conversion

class AcTextureWriter(TextureWriter):
    """TextureWriter that guarantees BC-compatible multiple-of-4 dimensions."""

    def _fit(self, width, height, cap=None):
        w, h = super()._fit(width, height, cap)
        w = max(4, ((w + 2) // 4) * 4)
        h = max(4, ((h + 2) // 4) * 4)
        return w, h


class AcMaterialBuilder:
    """Bakes Assetto Corsa KN5 materials to glTF 2.0 metallic-roughness + FoxEngine extras."""

    def __init__(self, store: AcTextureStore, textures: TextureWriter):
        self.store = store
        self.textures = textures
        self.cache: dict[str, Material] = {}
        self.report: list[str] = []
        self._flat_normal_cache: dict[str, bool] = {}
        self._detail_mean_cache: dict[str, np.ndarray] = {}

    def get(self, ac_mat: dict) -> Material:
        name = ac_mat["name"]
        if name not in self.cache:
            self.cache[name] = self._build(ac_mat)
        return self.cache[name]

    def _prop(self, ac_mat: dict, key: str, default: float = 0.0) -> float:
        p = ac_mat["props"].get(key)
        return float(p[0]) if p is not None else default

    def _detail_mean(self, tex_name: str) -> np.ndarray | None:
        if tex_name not in self._detail_mean_cache:
            src = self.store.find(tex_name)
            if src is None:
                self._detail_mean_cache[tex_name] = None
            else:
                rgba = self.store.load_rgba(src)
                self._detail_mean_cache[tex_name] = rgba[..., :3].mean(axis=(0, 1))
        return self._detail_mean_cache[tex_name]

    def _emit_texture(self, tex_name: str, srgb: bool = True, cutoff: float | None = None,
                      alpha_scale: float | None = None) -> str | None:
        src = self.store.find(tex_name)
        if src is None:
            return None
        stem = material_slug(Path(tex_name).stem)
        if alpha_scale is not None:
            rgba = self.store.load_rgba(src)
            rgba[..., 3] *= alpha_scale
            fmt = "BC7_UNORM_SRGB" if srgb else "BC7_UNORM"
            return self.textures.encode(f"{stem}_tinted.dds", rgba, fmt=fmt, cutoff=cutoff)
        if src.suffix.lower() == ".dds":
            w, h, _m, fmt = dds_info(src)
            # Re-encode if non-multiple-of-4 or if sRGB albedo is tagged linear
            needs_srgb_fix = srgb and not fmt.endswith("_SRGB")
            if fmt in DXGI_TEXCONV and (w % 4 == 0) and (h % 4 == 0) and not needs_srgb_fix:
                return self.textures.copy(src, cutoff=cutoff)
        rgba = self.store.load_rgba(src)
        fmt = "BC7_UNORM_SRGB" if srgb else "BC7_UNORM"
        return self.textures.encode(f"{stem}.dds", rgba, fmt=fmt, cutoff=cutoff)

    def _is_flat_normal(self, tex_name: str) -> bool:
        if tex_name not in self._flat_normal_cache:
            src = self.store.find(tex_name)
            if src is None:
                self._flat_normal_cache[tex_name] = True
            else:
                rgba = self.store.load_rgba(src)
                self._flat_normal_cache[tex_name] = bool(
                    np.ptp(rgba[..., 0]) < 0.03 and np.ptp(rgba[..., 1]) < 0.03
                )
        return self._flat_normal_cache[tex_name]

    def _is_metal_material(self, ac_mat: dict) -> bool:
        name_u = ac_mat["name"].upper()
        detail = ac_mat["resources"].get("txDetail", "").lower()
        if any(k in name_u for k in ("METAL", "M_DULL", "RIM_M", "PLANK_M", "BELT")):
            return True
        if "seamless_metals" in detail or "rim_detail" in detail:
            return True
        return False

    def _build(self, ac_mat: dict) -> Material:
        name = ac_mat["name"]
        slug = material_slug(name)
        shader = ac_mat["shader"]
        res = ac_mat["resources"]
        mat = Material(slug)

        # Mirror surface: chrome fallback behind the live planar mirror
        if name.lower() == "mirror":
            mat.base_color = TextureSlot(self.textures.solid(f"{slug}_base.dds", (230, 230, 230, 255)))
            mat.metal_rough = TextureSlot(self.textures.solid(f"{slug}_mr.dds", (255, 10, 255, 255)))
            self.report.append(f"{name}: mirror constant")
            return mat

        # Alpha mode
        is_glass = "glass" in name.lower()
        if ac_mat["alpha_tested"] or "AT" in shader.split("_"):
            mat.alpha_mode = "MASK"
            mat.alpha_cutoff = 0.5
        elif ac_mat["blend"] == 1:
            mat.alpha_mode = "BLEND"
        else:
            mat.alpha_mode = "OPAQUE"

        cutoff = 0.5 if mat.alpha_mode == "MASK" else None
        alpha_scale = GLASS_TINT_SCALE if (is_glass and mat.alpha_mode == "BLEND") else None

        # Detail parameters (ksPerPixelMultiMap*: albedo = lerp(txDiffuse * txDetail, txDiffuse, txDiffuse.a))
        use_detail = self._prop(ac_mat, "useDetail", 0.0) > 0.5
        detail_mult = self._prop(ac_mat, "detailUVMultiplier", 1.0)
        det_name = res.get("txDetail", "") if use_detail else ""
        det_mean = self._detail_mean(det_name) if det_name else None

        # Base color (txDiffuse):
        # AC ksPerPixelMultiMap*: albedo = lerp(txDiffuse * txDetail, txDiffuse, txDiffuse.a).
        # - When txDiffuse.a ~ 0 everywhere (cockpit tub, steering wheel carbon/plastic),
        #   keep txDiffuse as baseColor and wire txDetail with FoxEngine's "multiply"
        #   detailAlbedo so the tiled weave multiplies at full resolution.
        # - When txDiffuse.a mixes painted livery (a=1) and bare carbon (a=0), bake
        #   lerp(txDiffuse * detail_mean, txDiffuse, txDiffuse.a) into baseColor.
        diff_name = res.get("txDiffuse", "")
        diff_src = self.store.find(diff_name) if diff_name else None
        use_multiply_detail = False
        if diff_src is not None and det_mean is not None and mat.alpha_mode == "OPAQUE" and "MultiMap" in shader:
            rgba = self.store.load_rgba(diff_src).copy()
            a = rgba[..., 3:4]
            if float(a.max()) < 0.05 and detail_mult > 0.0:
                use_multiply_detail = True
                diff_path = self._emit_texture(diff_name, srgb=True, cutoff=cutoff)
                mat.base_color = TextureSlot(diff_path)
            else:
                rgba[..., :3] = rgba[..., :3] * (det_mean[None, None, :] * (1.0 - a) + a)
                rgba[..., 3] = 1.0
                mat.base_color = TextureSlot(
                    self.textures.encode(f"{slug}_base.dds", rgba, fmt="BC7_UNORM_SRGB")
                )
        else:
            diff_path = self._emit_texture(diff_name, srgb=True, cutoff=cutoff, alpha_scale=alpha_scale)
            if diff_path:
                mat.base_color = TextureSlot(diff_path)
            else:
                mat.base_color = TextureSlot(self.textures.solid(f"{slug}_base.dds", (128, 128, 128, 255)))

        # Normal map (txNormal)
        nrm_name = res.get("txNormal", "")
        if nrm_name and not self._is_flat_normal(nrm_name):
            nrm_path = self._emit_texture(nrm_name, srgb=False)
            if nrm_path:
                mat.normal = TextureSlot(nrm_path)

        # Metallic-roughness + clearcoat
        fresnel_max = self._prop(ac_mat, "fresnelMaxLevel", 0.1)
        spec_exp = self._prop(ac_mat, "ksSpecularEXP", 25.0)
        is_metal = self._is_metal_material(ac_mat)
        maps_name = res.get("txMaps", "")
        maps_src = self.store.find(maps_name) if maps_name else None

        if is_glass:
            mat.metal_rough = TextureSlot(self.textures.solid(f"{slug}_mr.dds", (255, 13, 0, 255)))
        elif shader == "ksTyres":
            mat.metal_rough = TextureSlot(self.textures.solid(f"{slug}_mr.dds", (255, 212, 0, 255)))
        elif maps_src is not None:
            ac_maps = self.store.load_rgba(maps_src)
            # AC txMaps: R = specular intensity, G = glossiness, B = reflection/coat
            gloss = ac_maps[..., 1]
            refl = ac_maps[..., 2]
            rough = np.clip(1.0 - 0.85 * gloss, 0.08, 0.94)
            if is_metal:
                metal = np.clip(0.35 + 0.55 * refl, 0.2, 0.92)
            else:
                metal = np.zeros_like(rough)
            packed = np.stack([np.ones_like(rough), rough, metal, np.ones_like(rough)], axis=-1)
            mat.metal_rough = TextureSlot(self.textures.encode(f"{slug}_mr.dds", packed, fmt="BC7_UNORM"))
            if not is_metal and fresnel_max > 0.25:
                mat.clearcoat_factor = min(1.0, fresnel_max)
                mat.clearcoat_roughness = max(0.04, min(0.35, 1.0 - min(spec_exp, 200.0) / 220.0))
        else:
            # Estimate roughness from Blinn-Phong exponent
            rough_val = float(np.clip(np.sqrt(2.0 / (max(spec_exp, 2.0) + 2.0)), 0.08, 0.92))
            metal_val = 0.85 if is_metal else 0.0
            r8 = int(round(rough_val * 255))
            m8 = int(round(metal_val * 255))
            mat.metal_rough = TextureSlot(self.textures.solid(f"{slug}_mr.dds", (255, r8, m8, 255)))
            if not is_metal and fresnel_max > 0.25 and mat.alpha_mode == "OPAQUE":
                mat.clearcoat_factor = min(1.0, fresnel_max)
                mat.clearcoat_roughness = 0.08

        # Tiled micro-detail albedo ("multiply" on pure-detail parts) & detail normal
        if use_detail and detail_mult > 0.0:
            if use_multiply_detail and det_name:
                det_path = self._emit_texture(det_name, srgb=True)
                if det_path:
                    mat.detail_albedo = TextureSlot(det_path, 0, (detail_mult, detail_mult))
                    mat.detail_albedo_mode = "multiply"
                    mat.detail_albedo_strength = 1.0
            det_nrm = res.get("txNormalDetail", "")
            if det_nrm and not self._is_flat_normal(det_nrm):
                dn_path = self._emit_texture(det_nrm, srgb=False)
                if dn_path:
                    mat.detail_normal = TextureSlot(dn_path, 0, (detail_mult, detail_mult))

        self.report.append(
            f"{name}: {shader} base={diff_name or '-'} nrm={'tex' if mat.normal else '-'} "
            f"mr={'tex' if maps_src else 'const'} {mat.alpha_mode}"
            + (f" coat={mat.clearcoat_factor:.2f}" if mat.clearcoat_factor > 0 else "")
        )
        return mat


# --------------------------------------------------------------------------- geometry helpers

def hull_points(points: np.ndarray, max_points: int = 96) -> np.ndarray:
    """Extreme vertices along a Fibonacci sphere, thinned to <= max_points."""
    n = max_points * 2
    golden = np.pi * (3.0 - np.sqrt(5.0))
    i = np.arange(n, dtype=np.float64)
    y = 1.0 - (i / (n - 1)) * 2.0
    r = np.sqrt(np.maximum(0.0, 1.0 - y * y))
    dirs = np.stack([np.cos(golden * i) * r, y, np.sin(golden * i) * r], axis=1)
    idx = np.unique(np.argmax(points @ dirs.T, axis=0))
    return points[idx[:max_points]]


def transform_mesh_verts(verts: np.ndarray, world_mat: np.ndarray):
    """Transform KN5 mesh vertices (pos, nrm, uv, tan) to KN5 world space."""
    R = world_mat[:3, :3]
    T = world_mat[3, :3]
    pos = verts[:, 0:3].astype(np.float64) @ R + T
    # Inverse-transpose for normals (handles any non-uniform scale)
    try:
        R_inv_t = np.linalg.inv(R).T
    except np.linalg.LinAlgError:
        R_inv_t = R
    nrm = verts[:, 3:6].astype(np.float64) @ R_inv_t
    nlen = np.linalg.norm(nrm, axis=1, keepdims=True)
    nrm = np.where(nlen > 1e-8, nrm / np.maximum(nlen, 1e-8), [0.0, 1.0, 0.0])
    uv = verts[:, 6:8].astype(np.float64)
    tan = verts[:, 8:11].astype(np.float64) @ R
    tlen = np.linalg.norm(tan, axis=1, keepdims=True)
    tan = np.where(tlen > 1e-8, tan / np.maximum(tlen, 1e-8), [1.0, 0.0, 0.0])
    # Reconstruct bitangent in KN5 space
    btan = np.cross(nrm, tan)
    return pos, nrm, uv, tan, btan


def collect_kn5(kn5: Kn5):
    """Walk KN5 tree, returning (mesh_records, wheel_pivots, wheel_axes, steer_pivot, steer_axis)."""
    records = []
    wheel_pivots: dict[str, np.ndarray] = {}
    wheel_axes: dict[str, np.ndarray] = {}
    steer_pivot: np.ndarray | None = None
    steer_axis: np.ndarray | None = None

    def walk(node: dict, parent_mat: np.ndarray, group):
        if not node["active"]:
            return
        name = node["name"]
        if SKIP_NODES.match(name):
            return
        world_mat = (node["mat"] @ parent_mat) if node["cls"] == 1 else parent_mat
        name_u = name.upper()

        cur_group = group
        if name_u in WHEEL_NODES:
            w = WHEEL_NODES[name_u]
            cur_group = ("wheel", w)
            wheel_pivots.setdefault(w, world_mat[3, :3].copy())
            ax = world_mat[0, :3].copy()
            alen = float(np.linalg.norm(ax))
            if alen > 1e-8:
                ax /= alen
                if ax[0] < 0.0:
                    ax = -ax
                wheel_axes.setdefault(w, ax)
        elif name_u in SPINDLE_NODES:
            cur_group = ("spindle", SPINDLE_NODES[name_u])
        elif name_u in STEERING_WHEEL_NODES:
            nonlocal steer_pivot, steer_axis
            cur_group = "steering_wheel"
            steer_pivot = world_mat[3, :3].copy()
            # Column axis is +Z of the STEER_HR dummy
            steer_axis = world_mat[2, :3].copy()

        if node["cls"] in (2, 3) and node.get("visible", True) and node.get("is_renderable", True):
            ac_mat = kn5.materials[node["mat_id"]]
            if ac_mat["name"] not in SKIP_MATERIALS and len(node["idx"]) >= 3:
                pos, nrm, uv, tan, btan = transform_mesh_verts(node["verts"], world_mat)
                tris = node["idx"].astype(np.int64).reshape(-1, 3)
                # Flip winding if world_mat has negative determinant (mirrored dummy)
                if np.linalg.det(world_mat[:3, :3]) < 0.0:
                    tris = tris[:, [0, 2, 1]]
                records.append((cur_group, name, ac_mat, pos, nrm, uv, tan, btan, tris))

        for child in node["children"]:
            walk(child, world_mat, cur_group)

    walk(kn5.root, np.eye(4, dtype=np.float64), "body")
    return records, wheel_pivots, wheel_axes, steer_pivot, steer_axis


def align_axis_to_x(axis: np.ndarray) -> np.ndarray:
    """Row-vector 3x3 minimal rotation mapping unit `axis` (with axis[0] >= 0) onto (+1, 0, 0)."""
    a = np.asarray(axis, dtype=np.float64)
    alen = float(np.linalg.norm(a))
    if alen < 1e-8:
        return np.eye(3, dtype=np.float64)
    a = a / alen
    if a[0] < 0.0:
        a = -a
    c = float(a[0])
    if c >= 1.0 - 1e-12:
        return np.eye(3, dtype=np.float64)
    # Rodrigues for column-vector rotation a -> (1, 0, 0), transposed for row vectors (v @ R).
    u = np.array([0.0, a[2], -a[1]], dtype=np.float64)
    K = np.array([
        [0.0, -u[2], u[1]],
        [u[2], 0.0, -u[0]],
        [-u[1], u[0], 0.0],
    ], dtype=np.float64)
    R_col = np.eye(3, dtype=np.float64) + K + (K @ K) / (1.0 + c)
    return R_col.T


def compute_wheel_align_matrices(records, wheel_axes: dict[str, np.ndarray]) -> dict[str, np.ndarray]:
    """Strip static KN5 camber/toe so each wheel's local spin axis is (+1, 0, 0).

    Uses the WHEEL_* dummy's local X axis when tilted, falling back to tire-geometry
    PCA when static camber/toe was baked directly into vertices under an identity dummy.
    """
    tire_pts: dict[str, list[np.ndarray]] = {}
    for group, _name, ac_mat, pos, *_ in records:
        if isinstance(group, tuple) and group[0] == "wheel" and ac_mat["shader"] == "ksTyres":
            tire_pts.setdefault(group[1], []).append(pos)

    out: dict[str, np.ndarray] = {}
    for w in WHEELS:
        ax = wheel_axes.get(w)
        if ax is not None and 1.0 - float(ax[0]) > 1e-7:
            out[w] = align_axis_to_x(ax)
            continue
        pts_list = tire_pts.get(w)
        if pts_list:
            pts = np.concatenate(pts_list, axis=0)
            pts_c = pts - pts.mean(axis=0, keepdims=True)
            cov = (pts_c.T @ pts_c) / max(len(pts_c), 1)
            _vals, vecs = np.linalg.eigh(cov)
            pca_ax = vecs[:, 0]
            if pca_ax[0] < 0.0:
                pca_ax = -pca_ax
            # Only apply PCA alignment if the tire is meaningfully tilted (> 0.25 deg)
            if float(pca_ax[0]) < np.cos(np.radians(0.25)):
                out[w] = align_axis_to_x(pca_ax)
                continue
        out[w] = np.eye(3, dtype=np.float64)
    return out


def symmetrize_wheel_centers(pivots: dict[str, np.ndarray]) -> dict[str, np.ndarray]:
    missing = [w for w in WHEELS if w not in pivots]
    if missing:
        raise SystemExit(f"Missing wheel nodes in KN5: {missing}")
    out = dict(pivots)
    for left, right in (("fl", "fr"), ("rl", "rr")):
        half_track = 0.5 * (abs(out[left][0]) + abs(out[right][0]))
        y, z = 0.5 * (out[left][1:] + out[right][1:])
        for w in (left, right):
            sign = 1.0 if out[w][0] >= 0 else -1.0
            out[w] = np.array([sign * half_track, y, z], dtype=np.float64)
    return out


def fit_mirrors(records, z_mid: float) -> list[dict]:
    """Fit planar mirror entries from Mirror-material meshes in Engine space."""
    entries = []
    for _group, mesh_name, ac_mat, pos, _nrm, _uv, _tan, _btan, tris in records:
        if ac_mat["name"].lower() != "mirror":
            continue
        # Convert KN5 world -> Engine space: (-x, y, z - z_mid)
        pts_eng = (pos - np.array([0.0, 0.0, z_mid])) * np.array([-1.0, 1.0, 1.0])
        for comp in tri_components(tris):
            v_idx = np.unique(tris[comp])
            pts = pts_eng[v_idx]
            if len(pts) < 3:
                continue
            center, normal, width, height, outline = fit_plane(pts)
            side = "right" if center[0] > 0.1 else ("left" if center[0] < -0.1 else "center")
            entries.append({
                "name": side,
                "position": rounded(center, 4),
                "normal": rounded(normal, 4),
                "size": [round(float(width), 4), round(float(height), 4)],
                "resolution": 512,
                "outline": [[round(float(x), 4), round(float(y), 4)] for x, y in outline],
            })
    return entries


def read_collider_points(collider_path: Path, z_mid: float) -> np.ndarray | None:
    if not collider_path.is_file():
        return None
    ckn5 = Kn5(collider_path)
    pts_all = []

    def walk(node, parent_mat):
        m = (node["mat"] @ parent_mat) if node["cls"] == 1 else parent_mat
        if node["cls"] == 2:
            p = node["verts"][:, :3].astype(np.float64) @ m[:3, :3] + m[3, :3]
            pts_all.append(p)
        for c in node["children"]:
            walk(c, m)

    walk(ckn5.root, np.eye(4, dtype=np.float64))
    if not pts_all:
        return None
    pts = np.concatenate(pts_all, axis=0)
    # KN5 -> Engine space: (-x, y, z - z_mid)
    return (pts - np.array([0.0, 0.0, z_mid])) * np.array([-1.0, 1.0, 1.0])


# --------------------------------------------------------------------------- main

def find_main_kn5(car_dir: Path) -> Path:
    kn5s = [p for p in car_dir.glob("*.kn5")
            if p.stem.lower() != "collider" and "_lod_" not in p.stem.lower()]
    if not kn5s:
        raise SystemExit(f"No main .kn5 found in {car_dir}")
    return max(kn5s, key=lambda p: p.stat().st_size)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("car_dir", type=Path, help="Assetto Corsa car directory")
    ap.add_argument("--skin", default=None, help="Skin folder name under <car_dir>/skins/")
    ap.add_argument("--kn5", type=Path, default=None, help="Explicit main .kn5 path")
    ap.add_argument("--out", type=Path, required=True, help="Output FoxEngine vehicle directory")
    ap.add_argument("--max-texture-size", type=int, default=2048)
    args = ap.parse_args()

    kn5_path = args.kn5 if args.kn5 else find_main_kn5(args.car_dir)
    skin_dir = None
    if args.skin:
        skin_dir = args.car_dir / "skins" / args.skin
        if not skin_dir.is_dir():
            raise SystemExit(f"Skin directory not found: {skin_dir}")
    else:
        skins_root = args.car_dir / "skins"
        if skins_root.is_dir():
            candidates = sorted(p for p in skins_root.iterdir() if p.is_dir())
            if candidates:
                skin_dir = candidates[0]

    print(f"Loading KN5: {kn5_path.name} (skin: {skin_dir.name if skin_dir else 'embedded'})")
    kn5 = Kn5(kn5_path)
    records, raw_pivots, raw_wheel_axes, steer_pivot, steer_axis = collect_kn5(kn5)
    wheel_centers = symmetrize_wheel_centers(raw_pivots)
    wheel_align = compute_wheel_align_matrices(records, raw_wheel_axes)
    z_mid = 0.5 * (wheel_centers["fl"][2] + wheel_centers["rl"][2])

    args.out.mkdir(parents=True, exist_ok=True)
    store = AcTextureStore(kn5, skin_dir)
    textures = AcTextureWriter(args.out, args.max_texture_size)
    builder = AcMaterialBuilder(store, textures)

    groups: dict = {}
    tire_extent: dict[str, list[np.ndarray]] = {}
    try:
        for group, mesh_name, ac_mat, pos, nrm, uv, tan, btan, tris in records:
            align = None
            if group == "body":
                center = np.array([0.0, 0.0, z_mid], dtype=np.float64)
            elif group == "steering_wheel":
                center = steer_pivot if steer_pivot is not None else np.array([0.0, 0.0, z_mid])
            else:
                center = wheel_centers[group[1]]
                align = wheel_align[group[1]]

            rel_pos = pos - center
            if align is not None:
                rel_pos = rel_pos @ align
                nrm = nrm @ align
                tan = tan @ align
                btan = btan @ align

            # KN5 -> glTF: (-x, y, -z)
            g_pos = rel_pos * KN5_TO_GLTF
            g_nrm = nrm * KN5_TO_GLTF
            g_tan = tan * KN5_TO_GLTF
            g_btan = btan * KN5_TO_GLTF

            a, b, c = g_pos[tris[:, 0]], g_pos[tris[:, 1]], g_pos[tris[:, 2]]
            valid = np.linalg.norm(np.cross(b - a, c - a), axis=1) > 1e-12
            if not valid.any():
                continue

            mat = builder.get(ac_mat)
            prims = groups.setdefault(group, {})
            prim = prims.setdefault(mat.name, Primitive(mat))
            prim.add(g_pos, g_nrm, uv, uv, uv, g_tan, g_btan, tris[valid])

            if isinstance(group, tuple) and group[0] == "wheel" and ac_mat["shader"] == "ksTyres":
                tire_extent.setdefault(group[1], []).append(g_pos)

        out_files = {}
        for group, prims in sorted(groups.items(), key=lambda kv: str(kv[0])):
            if group == "body":
                stem = "body"
            elif group == "steering_wheel":
                stem = "steering_wheel"
            else:
                stem = f"{group[0]}_{group[1]}"
            verts, tris = write_gltf(
                args.out / f"{stem}.gltf", stem, list(prims.values()),
                "FoxEngine Tools/External/AC/import_ac_vehicle.py",
            )
            out_files[stem] = (verts, tris, len(prims))

        # layout.json in Engine space
        wheels_layout = {}
        for w in WHEELS:
            t_pts = np.concatenate(tire_extent[w], axis=0)
            c_eng = (wheel_centers[w] - np.array([0.0, 0.0, z_mid])) * KN5_TO_GLTF * GLTF_TO_ENGINE
            wheels_layout[w] = {
                "center": rounded(c_eng),
                "radius": round(float(np.hypot(t_pts[:, 1], t_pts[:, 2]).max()), 5),
                "width": round(float(np.ptp(t_pts[:, 0])), 5),
            }

        body_pts = np.concatenate([np.concatenate(p.pos) for p in groups["body"].values()]) * GLTF_TO_ENGINE
        collider_pts = read_collider_points(args.car_dir / "collider.kn5", z_mid)
        hull_src = collider_pts if collider_pts is not None else body_pts
        layout = {
            "wheels": wheels_layout,
            "bodyBounds": {"min": rounded(body_pts.min(axis=0)), "max": rounded(body_pts.max(axis=0))},
            "hullPoints": [rounded(p) for p in hull_points(hull_src)],
        }
        (args.out / "layout.json").write_text(json.dumps(layout, indent=2), encoding="ascii")

        mirrors = fit_mirrors(records, z_mid)
        steer_info = None
        if steer_pivot is not None:
            sp_eng = (steer_pivot - np.array([0.0, 0.0, z_mid])) * np.array([-1.0, 1.0, 1.0])
            sa_eng = steer_axis * np.array([-1.0, 1.0, 1.0])
            sa_eng /= max(np.linalg.norm(sa_eng), 1e-8)
            steer_info = {"position": rounded(sp_eng, 4), "axis": rounded(sa_eng, 4)}

        print(f"Output: {args.out}")
        for stem, (v, t, m) in out_files.items():
            print(f"  {stem}.gltf: {v} verts, {t} tris, {m} materials")
        for w in WHEELS:
            print(f"  wheel {w}: {wheels_layout[w]}")
        print(f"  bodyBounds: {layout['bodyBounds']}, {len(layout['hullPoints'])} hull points")
        print(f"  {len(textures.written)} textures")
        if steer_info:
            print(f"  steeringWheel: {json.dumps(steer_info)}")
        if mirrors:
            print(f"  mirrors ({len(mirrors)}): {json.dumps(mirrors)}")
    finally:
        textures.cleanup()
        store.cleanup()


if __name__ == "__main__":
    main()
