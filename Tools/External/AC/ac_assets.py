"""Shared Assetto Corsa readers (KN5 meshes/textures, ACD physics archives).

Used by import_ac_vehicle.py and export_ac_physics.py. Reuses the glTF 2.0 and
BC-compressed DDS pipeline from Tools/External/LMU/lmu_assets.py so AC and LMU
vehicles share identical on-disk asset conventions.
"""

import shutil
import struct
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

REPO_ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO_ROOT / "Tools" / "External" / "LMU"))

from lmu_assets import (Material, Primitive, TextureSlot, TextureWriter,  # noqa: E402
                        load_rgba, material_slug, rounded, write_gltf)


# --------------------------------------------------------------------------- ACD

def _cdiv(a: int, b: int) -> int:
    return int(a / b)


def make_acd_key(car_name: str) -> bytes:
    """Derive Assetto Corsa's 8-octet data.acd key from the car directory name."""
    n = car_name
    o1 = sum(ord(c) for c in n) & 0xFF
    o2 = 0
    for i in range(0, len(n) - 1, 2):
        o2 = (o2 * ord(n[i])) - ord(n[i + 1])
    o2 &= 0xFF
    o3 = 0
    for i in range(1, len(n) - 3, 3):
        o3 = _cdiv(o3 * ord(n[i]), ord(n[i + 1]) + 0x1B) + (-0x1B - ord(n[i - 1]))
    o3 &= 0xFF
    o4 = 0x1683
    for i in range(1, len(n)):
        o4 -= ord(n[i])
    o4 &= 0xFF
    o5 = 0x42
    for i in range(1, len(n) - 4, 4):
        o5 = (ord(n[i]) + 0xF) * o5 * (ord(n[i - 1]) + 0xF) + 0x16
    o5 &= 0xFF
    o6 = 0x65
    for i in range(0, len(n) - 2, 2):
        o6 -= ord(n[i])
    o6 &= 0xFF
    o7 = 0xAB
    for i in range(0, len(n) - 2, 2):
        o7 %= ord(n[i])
    o7 &= 0xFF
    o8 = 0xAB
    for i in range(0, len(n) - 1):
        o8 = _cdiv(o8, ord(n[i])) + ord(n[i + 1])
    o8 &= 0xFF
    return f"{o1}-{o2}-{o3}-{o4}-{o5}-{o6}-{o7}-{o8}".encode("ascii")


def unpack_acd(acd_path: Path, car_name: str | None = None) -> dict[str, bytes]:
    """Unpack an Assetto Corsa data.acd archive into {filename: bytes}."""
    acd_path = Path(acd_path)
    if car_name is None:
        car_name = acd_path.parent.name
    raw = acd_path.read_bytes()
    key = make_acd_key(car_name)
    pos = 8 if struct.unpack_from("<i", raw, 0)[0] == -1111 else 0
    files: dict[str, bytes] = {}
    while pos < len(raw):
        name_len = struct.unpack_from("<I", raw, pos)[0]
        pos += 4
        name = raw[pos:pos + name_len].decode("ascii", errors="replace")
        pos += name_len
        data_len = struct.unpack_from("<I", raw, pos)[0]
        pos += 4
        enc = struct.unpack_from(f"<{data_len}i", raw, pos)
        pos += data_len * 4
        files[name] = bytes((enc[i] - key[i % len(key)]) & 0xFF for i in range(data_len))
    return files


def load_car_data(car_dir: Path) -> dict[str, bytes]:
    """Load AC physics files from <car_dir>/data/ if present, else <car_dir>/data.acd."""
    car_dir = Path(car_dir)
    data_dir = car_dir / "data"
    if data_dir.is_dir():
        return {p.name: p.read_bytes() for p in data_dir.iterdir() if p.is_file()}
    acd_path = car_dir / "data.acd"
    if not acd_path.is_file():
        raise SystemExit(f"Neither {data_dir} nor {acd_path} found")
    return unpack_acd(acd_path, car_dir.name)


# --------------------------------------------------------------------------- KN5

class Kn5:
    """Assetto Corsa KN5 (v5/v6) container: embedded textures, materials, node tree."""

    def __init__(self, path: Path):
        self.path = Path(path)
        d = self.path.read_bytes()
        if d[:6] != b"sc6969":
            raise ValueError(f"{path}: bad KN5 magic {d[:6]!r}")
        pos = 6
        self.version = struct.unpack_from("<I", d, pos)[0]
        pos += 4
        if self.version > 5:
            pos += 4  # unknown header field in v6

        tex_count = struct.unpack_from("<I", d, pos)[0]
        pos += 4
        self.textures: dict[str, bytes] = {}
        for _ in range(tex_count):
            active = struct.unpack_from("<I", d, pos)[0]
            pos += 4
            if active == 0:
                continue
            nlen = struct.unpack_from("<I", d, pos)[0]
            pos += 4
            name = d[pos:pos + nlen].decode("utf-8", errors="replace")
            pos += nlen
            dlen = struct.unpack_from("<I", d, pos)[0]
            pos += 4
            self.textures[name] = d[pos:pos + dlen]
            pos += dlen

        mat_count = struct.unpack_from("<I", d, pos)[0]
        pos += 4
        self.materials: list[dict] = []
        for _ in range(mat_count):
            nlen = struct.unpack_from("<I", d, pos)[0]
            pos += 4
            name = d[pos:pos + nlen].decode("utf-8", errors="replace")
            pos += nlen
            slen = struct.unpack_from("<I", d, pos)[0]
            pos += 4
            shader = d[pos:pos + slen].decode("utf-8", errors="replace")
            pos += slen
            blend = d[pos]
            alpha_tested = d[pos + 1]
            pos += 2
            depth_mode = struct.unpack_from("<I", d, pos)[0]
            pos += 4
            prop_count = struct.unpack_from("<I", d, pos)[0]
            pos += 4
            props = {}
            for _ in range(prop_count):
                plen = struct.unpack_from("<I", d, pos)[0]
                pos += 4
                pname = d[pos:pos + plen].decode("utf-8", errors="replace")
                pos += plen
                v1 = struct.unpack_from("<f", d, pos)[0]
                v2 = struct.unpack_from("<2f", d, pos + 4)
                v3 = struct.unpack_from("<3f", d, pos + 12)
                v4 = struct.unpack_from("<4f", d, pos + 24)
                pos += 40
                props[pname] = (v1, v2, v3, v4)
            res_count = struct.unpack_from("<I", d, pos)[0]
            pos += 4
            resources = {}
            for _ in range(res_count):
                rlen = struct.unpack_from("<I", d, pos)[0]
                pos += 4
                rname = d[pos:pos + rlen].decode("utf-8", errors="replace")
                pos += rlen
                _slot = struct.unpack_from("<I", d, pos)[0]
                pos += 4
                tlen = struct.unpack_from("<I", d, pos)[0]
                pos += 4
                tname = d[pos:pos + tlen].decode("utf-8", errors="replace")
                pos += tlen
                resources[rname] = tname
            self.materials.append({
                "name": name,
                "shader": shader,
                "blend": blend,
                "alpha_tested": alpha_tested,
                "depth_mode": depth_mode,
                "props": props,
                "resources": resources,
            })

        def read_node():
            nonlocal pos
            cls = struct.unpack_from("<I", d, pos)[0]
            pos += 4
            nlen = struct.unpack_from("<I", d, pos)[0]
            pos += 4
            name = d[pos:pos + nlen].decode("utf-8", errors="replace")
            pos += nlen
            child_count = struct.unpack_from("<I", d, pos)[0]
            pos += 4
            active = d[pos]
            pos += 1
            node = {"cls": cls, "name": name, "active": bool(active), "children": []}
            if cls == 1:
                # Row-vector 4x4 transform matrix (DirectX / AC convention)
                node["mat"] = np.frombuffer(d, "<f4", 16, pos).reshape(4, 4).astype(np.float64)
                pos += 64
            elif cls == 2:
                node["cast_shadows"] = bool(d[pos])
                node["visible"] = bool(d[pos + 1])
                node["transparent"] = bool(d[pos + 2])
                pos += 3
                vcnt = struct.unpack_from("<I", d, pos)[0]
                pos += 4
                verts = np.frombuffer(d, "<f4", vcnt * 11, pos).reshape(vcnt, 11).copy()
                pos += vcnt * 44
                icnt = struct.unpack_from("<I", d, pos)[0]
                pos += 4
                idx = np.frombuffer(d, "<u2", icnt, pos).copy()
                pos += icnt * 2
                mat_id, _layer = struct.unpack_from("<2I", d, pos)
                pos += 8
                _lod_in, _lod_out = struct.unpack_from("<2f", d, pos)
                pos += 8
                pos += 16  # bounding sphere
                node["is_renderable"] = bool(d[pos])
                pos += 1
                node["verts"] = verts
                node["idx"] = idx
                node["mat_id"] = mat_id
            elif cls == 3:
                node["cast_shadows"] = bool(d[pos])
                node["visible"] = bool(d[pos + 1])
                node["transparent"] = bool(d[pos + 2])
                pos += 3
                bcnt = struct.unpack_from("<I", d, pos)[0]
                pos += 4
                for _ in range(bcnt):
                    blen = struct.unpack_from("<I", d, pos)[0]
                    pos += 4
                    pos += blen + 64
                vcnt = struct.unpack_from("<I", d, pos)[0]
                pos += 4
                verts = np.frombuffer(d, "<f4", vcnt * 19, pos).reshape(vcnt, 19)[:, :11].copy()
                pos += vcnt * 76
                icnt = struct.unpack_from("<I", d, pos)[0]
                pos += 4
                idx = np.frombuffer(d, "<u2", icnt, pos).copy()
                pos += icnt * 2
                mat_id, _layer = struct.unpack_from("<2I", d, pos)
                pos += 8
                node["is_renderable"] = True
                node["verts"] = verts
                node["idx"] = idx
                node["mat_id"] = mat_id
            else:
                raise ValueError(f"{path}: unknown KN5 node class {cls} at {pos}")
            for _ in range(child_count):
                node["children"].append(read_node())
            return node

        self.root = read_node()


class AcTextureStore:
    """Resolves AC texture names from a skin directory first, then KN5 embedded textures."""

    def __init__(self, kn5: Kn5, skin_dir: Path | None = None):
        self._tmp = Path(tempfile.mkdtemp(prefix="fox_ac_tex_"))
        self._by_lower: dict[str, Path] = {}
        self._by_stem: dict[str, Path] = {}

        # 1. Extract KN5 embedded textures
        for name, blob in kn5.textures.items():
            safe = name.replace("\\", "_").replace("/", "_")
            dst = self._tmp / safe
            dst.write_bytes(blob)
            self._register(name, dst)

        # 2. Skin directory overrides (skin wins on name or stem clash)
        if skin_dir and skin_dir.is_dir():
            for p in skin_dir.iterdir():
                if p.is_file() and p.suffix.lower() in (".dds", ".png", ".tga", ".jpg", ".jpeg"):
                    self._register(p.name, p)

    def _register(self, name: str, path: Path):
        low = name.lower()
        self._by_lower[low] = path
        self._by_stem[Path(low).stem] = path

    def find(self, name: str) -> Path | None:
        if not name:
            return None
        low = name.lower()
        if low in self._by_lower:
            return self._by_lower[low]
        return self._by_stem.get(Path(low).stem)

    def load_rgba(self, path: Path) -> np.ndarray:
        """Load DDS or PNG/TGA as float32 RGBA in [0, 1]."""
        if path.suffix.lower() == ".dds":
            return load_rgba(path)
        return np.asarray(Image.open(path).convert("RGBA"), dtype=np.float32) / 255.0

    def cleanup(self):
        shutil.rmtree(self._tmp, ignore_errors=True)
