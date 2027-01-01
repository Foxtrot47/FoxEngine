"""Cockpit data of a Le Mans Ultimate car: driver camera, dash readout, driver arms, mirrors.

Used by import_lmu_vehicle.py. Everything comes from the files the game reads:

    *_cockpitinfo.ini   Eyepoint, SteeringWheelAxis and the gauges. The gauges are drawn into one
                        square texture ("readout") that the material named by ReadoutBackground
                        shows on the dash or steering wheel.
                        Text: position = Offset x Scale (fractions of the readout), one font texel
                        is Scale texels of a 1024 readout, AlignW 0 left, 1 centre, 2 right.
                        Bars and icons: Offset and Scale are the rectangle, UvMin..UvMax the region
                        of the texture. Orientation 0, 1, 3 fill right, up, left in Elements steps,
                        2 shows one of Elements frames side by side, the others switch on and off.
                        Past AltValue the region moves by AltUvOffset (the shift flash).
    *.cam               the COCKPIT camera: vertical field of view, pitch (radians), offset
    Font_*.tga          16 cells per row from ' ', separated by pure blue lines; a (0, 20, 0) mark
                        in a cell's first rows is the glyph's advance
    *_STEER.ANM         one pose per degree of steering wheel, from 360 left to 359 right: frame
                        360 is straight ahead. A track is the bone's motion in its own bind frame.
    *_Driver_LOD0.gmt   bone records (name, bind matrix) and three weights per vertex; each
                        material indexes the bones from its own offset

Fonts and the flag textures live in the game's Core/Vehicles/Cmaps.mas (lmu-gamerip
tools/dump_mas_entries.py); without that dump the text is drawn with stand-in Arial glyphs.
"""

import json
import re
import struct
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

from lmu_assets import FACE_DTYPE, load_rgba

GMT_TO_ENGINE = np.array([-1.0, 1.0, -1.0])
READOUT_TEXTURE = "textures/dash_readout.dds"  # the engine shows the live readout on materials using it
POSE_STEP = 3            # degrees of steering wheel between exported arm poses
FIRST_CHAR = 32
FONT_CELL = 64

NUMBER = re.compile(r"[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?")


def numbers(text):
    return [float(x) for x in NUMBER.findall(text)]


def read_keys(path):
    """key (lower case) -> value of a flat .ini; LMU uses the last value of a repeated key."""
    keys = {}
    for raw in path.read_text(encoding="latin-1").splitlines():
        line = raw.split("//")[0].strip()
        if "=" in line:
            key, value = line.split("=", 1)
            keys[key.strip().lower()] = value.strip()
    return keys


# --------------------------------------------------------------------------- camera

def cockpit_camera(cam_path):
    """(vertical fov in degrees, pitch in degrees, offset) of the .cam's COCKPIT camera."""
    text = re.sub(r"//.*", "", cam_path.read_text(encoding="latin-1"))
    block = re.search(r"LocalCam\s*=\s*COCKPIT\s*\{(.*?)\}", text, re.S | re.I)
    if not block:
        raise SystemExit(f"{cam_path.name}: no COCKPIT camera")
    value = lambda key: numbers(re.search(key + r"\s*=\s*\(([^)]*)\)", block.group(1), re.I).group(1))
    return value("Fov")[1], round(float(np.degrees(value("OrientationOffset")[0])), 3), value("PositionOffset")


# --------------------------------------------------------------------------- fonts

def lmu_font(path):
    """(alpha image, cell height, [[x, y, width, advance], ...] from ' ') of a gMotor font."""
    rgba = (load_rgba(path) * 255 + 0.5).astype(int)
    colors = rgba[..., 0] << 16 | rgba[..., 1] << 8 | rgba[..., 2]
    line = colors == colors[0, 0]
    rows = np.where(line.mean(axis=1) > 0.85)[0]
    columns = np.where(line.mean(axis=0) > 0.85)[0]
    # Advances are marked at the cells' tops in one colour, a few texels per cell.
    tops = np.unique(np.clip(rows[:-1, None] + np.arange(4), 0, len(colors) - 1))
    near, count = np.unique(colors[tops], return_counts=True)
    candidates = [(int(n), c) for c, n in zip(near, count) if 20 <= n < 1000 and n > 0.9 * (colors == c).sum()]
    mark = colors == max(candidates)[1] if candidates else np.zeros_like(line)
    glyphs = []
    for top, bottom in zip(rows[:-1] + 1, rows[1:]):
        for left, right in zip(columns[:-1] + 1, columns[1:]):
            marks = np.where(mark[top - 1:min(top + 3, bottom), left:right].any(axis=0))[0]
            advance = (marks.min() + marks.max()) / 2.0 if len(marks) else float(right - left)
            glyphs.append([int(left), int(top), int(min(advance + 1, right - left)), round(float(advance), 1)])
    alpha = np.where(line | mark, 0, rgba[..., 3]) / 255.0
    return alpha, int(rows[1] - rows[0]), glyphs


def stand_in_font(name):
    """An Arial atlas with the proportions of LMU's fonts, for fonts that are not in the archives."""
    large = "LARGE" in name.upper()
    size = 60 if large else 46
    font = ImageFont.truetype("arialbd.ttf" if "BOLD" in name.upper() else "arial.ttf", size)
    image = Image.new("L", (1024, 512), 0)
    draw = ImageDraw.Draw(image)
    glyphs = []
    for i in range(128 - FIRST_CHAR):
        x, y = (i % 16) * FONT_CELL, (i // 16) * FONT_CELL
        char = chr(FIRST_CHAR + i)
        draw.text((x + 2, y + 49), char, fill=255, font=font, anchor="ls")
        advance = min(font.getlength(char) + 2, FONT_CELL - 1)
        glyphs.append([x, y, int(min(advance + 1, FONT_CELL - 1)), round(advance, 1)])
    return np.asarray(image).astype(np.float32) / 255.0, FONT_CELL, glyphs


# --------------------------------------------------------------------------- dash

def split_gauges(keys):
    """Gauge names by kind: texts carry a <name>Font, bars and icons a <name>Elements."""
    texts = [k[:-4] for k in keys if k.endswith("font") and k[:-4] + "offset" in keys]
    bars = [k[:-8] for k in keys if k.endswith("elements") and k[:-8] + "uvmin" in keys]
    return texts, bars


def argb(keys, key, default):
    value = numbers(keys.get(key, ""))
    return [round(v / 255.0, 3) for v in value[1:4] + value[:1]] if len(value) == 4 else default


def readout_material(keys):
    """The name of the readout material as the GMTs spell it (upper case)."""
    return keys.get("readoutbackground", "").upper()


def write_dash(out, raw, keys, textures):
    """dash.json: the readout's gauges with resolved textures and fonts."""
    texts, bars = split_gauges(keys)
    fonts, missing = {}, []

    def font(name):
        stem = re.sub(r"\.(tga|bmp|dds)$", "", name, flags=re.I)
        key = stem.lower()
        if key not in fonts:
            path = raw.find(stem + ".tga")
            if path is None:
                missing.append(stem)
            alpha, height, glyphs = lmu_font(path) if path else stand_in_font(stem)
            alpha = np.pad(alpha, [(0, -n % 4) for n in alpha.shape])  # BC7 blocks
            rgba = np.ones(alpha.shape + (4,), np.float32)
            rgba[..., 3] = alpha
            fonts[key] = {"texture": textures.encode(f"dash_font_{key}.dds", rgba, "BC7_UNORM"),
                          "size": [alpha.shape[1], alpha.shape[0]], "height": height, "glyphs": glyphs}
        return key

    # The readout is as large as its background texture, and a font texel is one of its texels.
    background = raw.json(readout_material(keys)) or {}
    stem = next((t.get("Texture") for t in background.get("textures") or [] if t.get("Name") == "sTex0"), "")
    path = raw.texture(stem) or raw.find(re.sub(r"\.\w+$", "", stem) + ".tga")
    size = Image.open(path).size[0] if path else 1024
    dash = {"format": "FoxDash", "version": 1, "size": size,
            "rpm": [numbers(keys.get("rpmdisplayminvalue", "0"))[0], numbers(keys.get("rpmdisplaymaxvalue", "1"))[0]],
            "rpmAlt": numbers(keys.get("rpmaltdisplayminvalue", "") or keys.get("rpmdisplaymaxvalue", "1"))[0],
            "texts": [], "bars": []}
    for name in texts:
        scale, offset = numbers(keys.get(name + "scale", "(1, 1)")), numbers(keys[name + "offset"])
        dash["texts"].append({
            "value": name, "font": font(keys[name + "font"]), "scale": scale,
            "position": [round(offset[0] * scale[0], 5), round(offset[1] * scale[1], 5)],
            "align": int(numbers(keys.get(name + "alignw", "0"))[0]),
            "alignV": int(numbers(keys.get(name + "alignh", "0"))[0]),
            "color": argb(keys, name + "alphacolor", [1.0, 1.0, 1.0, 1.0])[:3],
            "default": keys.get(name + "defaultvalue", ""),
        })
    images = {}
    for name in bars:
        stem = re.sub(r"\.(tga|bmp|dds)$", "", keys.get(name + "texture", ""), flags=re.I)
        path = raw.texture(stem) or raw.find(stem + ".tga")
        if path is None:
            continue
        if stem.lower() not in images:
            images[stem.lower()] = textures.encode(f"dash_{stem.lower()}.dds", load_rgba(path), "BC7_UNORM_SRGB")
        pair = lambda key, default="(0, 0)": numbers(keys.get(name + key, default))
        dash["bars"].append({
            "value": name, "texture": images[stem.lower()], "position": pair("offset"), "size": pair("scale"),
            "uv": pair("uvmin") + pair("uvmax", "(1, 1)"), "orientation": int(pair("orientation", "0")[0]),
            "elements": max(int(pair("elements", "1")[0]), 1), "max": pair("maxvalue", "1")[0],
            "color": argb(keys, name + "alphacolor", [1.0, 1.0, 1.0, 1.0]),
            "altValue": pair("altvalue", "0")[0], "altUvOffset": pair("altuvoffset"),
            "altColor": argb(keys, name + "altalphacolor", argb(keys, name + "alphacolor", [1.0, 1.0, 1.0, 1.0])),
        })
    dash["fonts"] = fonts
    text = json.dumps(dash, indent=1)
    text = re.sub(r"\[\s*(-?[\d.e-]+(?:,\s*-?[\d.e-]+)*)\s*\]", lambda m: "[" + re.sub(r"\s+", " ", m.group(1)) + "]", text)
    (out / "dash.json").write_text(text + "\n", encoding="ascii", newline="\n")
    if missing:
        print(f"warning: stand-in dash fonts for {', '.join(missing)}")


# --------------------------------------------------------------------------- cabin occlusion

CABIN_VOXEL = 0.05     # m
CABIN_RANGE = 1.0      # m of distance at the texel value 255


def write_cabin_volume(out, raw, place, read_gmt):
    """cockpit_sdf.dds: distance to the cabin's shell, from the mesh LMU bakes its own reflection
    occlusion volume from (its windows are holes). Returns the vehicle.json entry, or None."""
    source = next((raw.files[n] for n in sorted(raw.files) if n.endswith("_cpit_sdf.gmt")), None)
    if source is None:
        return None
    from scipy.spatial import cKDTree
    gmt = read_gmt(source)
    corners = place(gmt.pos)[gmt.tris]
    # Points on every triangle, at most half a voxel apart.
    edge = np.linalg.norm(corners - np.roll(corners, 1, axis=1), axis=2).max(axis=1)
    points = []
    divisions = np.maximum(np.ceil(edge / (CABIN_VOXEL / 2)).astype(int), 1)
    for steps in np.unique(divisions):
        chosen = corners[divisions == steps]
        i, j = np.meshgrid(np.arange(steps + 1), np.arange(steps + 1), indexing="ij")
        inside = i + j <= steps
        u, v = i[inside] / steps, j[inside] / steps
        weights = np.stack([1 - u - v, u, v], axis=1)
        points.append(np.einsum("pk,tkc->tpc", weights, chosen).reshape(-1, 3))
    points = np.concatenate(points)
    low, high = points.min(axis=0), points.max(axis=0)
    count = np.ceil((high - low) / CABIN_VOXEL).astype(int) + 2
    center = 0.5 * (low + high)
    size = count * CABIN_VOXEL
    axes = [center[k] - 0.5 * size[k] + (np.arange(count[k]) + 0.5) * CABIN_VOXEL for k in range(3)]
    z, y, x = np.meshgrid(axes[2], axes[1], axes[0], indexing="ij")
    distance = cKDTree(points).query(np.stack([x, y, z], axis=-1).reshape(-1, 3), workers=-1)[0]
    texels = np.round(np.clip(distance / CABIN_RANGE, 0, 1) * 255).astype(np.uint8)
    header = [124, 0x1 | 0x2 | 0x4 | 0x8 | 0x1000 | 0x800000, count[1], count[0], count[0], count[2], 1] + [0] * 11
    header += [32, 0x4] + list(struct.unpack("<I", b"DX10")) + [0] * 5 + [0x1000, 0x200000, 0, 0, 0]
    dxgi_r8_unorm, volume = 61, 4
    (out / "cockpit_sdf.dds").write_bytes(
        b"DDS " + struct.pack("<31I", *map(int, header)) + struct.pack("<5I", dxgi_r8_unorm, volume, 0, 1, 0) +
        texels.tobytes())
    return {"volume": "cockpit_sdf.dds", "center": [round(float(v), 4) for v in center],
            "size": [round(float(v), 4) for v in size], "range": CABIN_RANGE}


# --------------------------------------------------------------------------- driver arms

def quaternion_matrices(q):
    """Rotation matrices for row vectors of the conjugates of the ANM's quaternions."""
    x, y, z, w = -q[..., 0], -q[..., 1], -q[..., 2], q[..., 3]
    m = np.empty(q.shape[:-1] + (3, 3))
    m[..., 0, 0], m[..., 0, 1], m[..., 0, 2] = 1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)
    m[..., 1, 0], m[..., 1, 1], m[..., 1, 2] = 2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)
    m[..., 2, 0], m[..., 2, 1], m[..., 2, 2] = 2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)
    return m


def read_animation(path):
    """bone name -> (positions, quaternions) per frame."""
    d = path.read_bytes()
    bones, at = {}, 0x60
    for _ in range(struct.unpack_from("<I", d, 0x5C)[0]):
        name = d[at:at + 32].split(b"\0", 1)[0].decode("latin-1").upper()
        count = struct.unpack_from("<I", d, at + 68)[0]
        keys = np.frombuffer(d, "<f4", count * 11, at + 72).reshape(count, 11).astype(np.float64)
        bones[name] = (keys[:, 1:4], keys[:, 7:11])
        at += 72 + count * 44
    return bones


class Skin:
    """Bones and vertex weights of a driver GMT."""

    def __init__(self, gmt, path):
        d = path.read_bytes()
        u32 = lambda o: struct.unpack_from("<I", d, o)[0]
        skip = 10 if u32(0x158) > u32(0x140) else 0
        at = 0x378 + skip + u32(0x14C) * 156 + u32(0x154) * FACE_DTYPE.itemsize + u32(0x15C) * 16
        self.names, self.bind = [], []
        for i in range(u32(0x164)):
            record = d[at + i * 240:at + (i + 1) * 240]
            self.names.append(record[12:44].split(b"\0", 1)[0].decode("latin-1").upper())
            self.bind.append(np.frombuffer(record, "<f4", 16, 32 + 36).reshape(4, 4).astype(np.float64))
        raw = np.frombuffer(d, "u1", len(gmt.pos) * gmt.stride, at + len(self.names) * 240).reshape(-1, gmt.stride)
        self.index = raw[:, 32:35].astype(np.int64)
        self.weight = raw[:, 36:39].astype(np.float64)
        self.weight /= np.maximum(self.weight.sum(axis=1, keepdims=True), 1e-6)
        origin = np.array([b[3, :3] for b in self.bind]) if self.bind else np.zeros((0, 3))
        # Every material has its own run of bones: the offset that puts the bones at their vertices.
        for material in np.unique(gmt.face_mat):
            used = np.unique(gmt.tris[gmt.face_mat == material])
            strong = used[self.weight[used, 0] > 0.6]
            if not len(self.bind) or not len(strong):
                continue
            count = self.index[used][self.weight[used] > 0].max() + 1
            first = self.index[strong, 0]
            centres = {k: gmt.pos[strong[first == k]].mean(axis=0) for k in np.unique(first)}
            cost = [np.mean([np.linalg.norm(c - origin[k + offset]) for k, c in centres.items()])
                    for offset in range(len(self.bind) - count + 1)]
            self.index[used] = np.minimum(self.index[used] + int(np.argmin(cost)), len(self.bind) - 1)


def write_driver_rig(path, prims, skin, animation, place, max_angle):
    """The skinned driver: geometry per material (glTF primitive order) and bone poses.

    `prims`: [(gmt, [face selections])], one entry per primitive. Row-vector 4x3 matrices take
    bind-pose vehicle-space points to the pose; poses run from -N to +N steps, + = right."""
    frames = len(next(iter(animation.values()))[0]) // 2
    steps = int(np.ceil(min(max_angle, frames - 1) / POSE_STEP))
    angles = np.arange(-steps, steps + 1) * POSE_STEP
    frame = np.clip(frames + angles, 0, 2 * frames - 1)
    # `place` is affine: its matrix from the images of the origin and the axes.
    corners = place(np.vstack([np.zeros(3), np.eye(3)]))
    to_vehicle = np.eye(4)
    to_vehicle[:3, :3], to_vehicle[3, :3] = corners[1:] - corners[0], corners[0]
    from_vehicle = np.linalg.inv(to_vehicle)

    poses = np.zeros((len(angles), len(skin.names), 4, 3), np.float32)
    for b, (name, bind) in enumerate(zip(skin.names, skin.bind)):
        motion = np.tile(np.eye(4), (len(angles), 1, 1))
        if name in animation:
            position, rotation = (track[frame] for track in animation[name])
            motion[:, :3, :3] = quaternion_matrices(rotation)
            motion[:, 3, :3] = position
        rest = np.eye(4)
        rest[:3, :3], rest[3, :3] = bind[:3, :3], bind[3, :3]
        world = np.linalg.inv(rest) @ motion @ rest
        poses[:, b] = (from_vehicle @ world @ to_vehicle)[:, :, :3]

    blob = bytearray(struct.pack("<4s4IfI", b"FXRG", 1, len(prims), len(skin.names), len(angles), POSE_STEP, steps))
    for gmt, tris in prims:
        # GMT_TO_ENGINE mirrors, so the winding turns with it: the engine culls the back faces.
        used, remap = np.unique(tris[:, ::-1], return_inverse=True)
        rotate = lambda v: v[used] * GMT_TO_ENGINE
        vertices = np.zeros(len(used), np.dtype([("v", "<f4", 14), ("bone", "u1", 4), ("weight", "u1", 4)]))
        vertices["v"] = np.hstack([place(gmt.pos[used] + gmt.pivot), rotate(gmt.nrm), gmt.uv[used],
                                   rotate(gmt.tangent), rotate(gmt.bitangent)])
        vertices["bone"][:, :3] = skin.index[used]
        vertices["weight"][:, :3] = np.round(skin.weight[used] * 255)
        blob += struct.pack("<2I", len(used), len(remap.reshape(-1)))
        blob += vertices.tobytes() + remap.reshape(-1).astype("<u4").tobytes()
    blob += poses.tobytes()
    path.write_bytes(bytes(blob))


# --------------------------------------------------------------------------- mirrors

MIRROR_MATERIAL = "MIRROR"
MAX_OUTLINE = 32        # k_maxMirrorOutline in MirrorRenderer.h
MIN_MIRROR_SIZE = 0.03  # m


def convex_hull(points):
    """Andrew's monotone chain; counter-clockwise, no repeated or collinear points."""
    pts = sorted(set(map(tuple, np.round(points, 6))))
    if len(pts) < 3:
        return pts

    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])

    half = []
    for chain in (pts, pts[::-1]):
        part = []
        for q in chain:
            while len(part) >= 2 and cross(part[-2], part[-1], q) <= 0:
                part.pop()
            part.append(q)
        half += part[:-1]
    return half


def thin(polygon, limit):
    """Drop the corner that changes the area least until `limit` corners remain."""
    polygon = list(polygon)
    while len(polygon) > limit:
        areas = []
        for i in range(len(polygon)):
            a, b, c = polygon[i - 1], polygon[i], polygon[(i + 1) % len(polygon)]
            areas.append(abs((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])))
        del polygon[int(np.argmin(areas))]
    return polygon


def components(tris):
    """Triangle index groups that share vertices."""
    parent = {}

    def find(v):
        while parent.setdefault(v, v) != v:
            parent[v] = parent[parent[v]]
            v = parent[v]
        return v

    for tri in tris:
        for v in tri[1:]:
            parent[find(v)] = find(tri[0])
    groups = {}
    for i, tri in enumerate(tris):
        groups.setdefault(find(tri[0]), []).append(i)
    return list(groups.values())


def fit_plane(points):
    """(center, normal facing the rear, width, height, outline) of a planar-ish point set."""
    mean = points.mean(axis=0)
    normal = np.linalg.svd(points - mean)[2][-1]
    if normal[2] > 0:  # mirrors face the driver, behind them
        normal = -normal
    up = np.array([0.0, 1.0, 0.0]) - normal * normal[1]
    up /= np.linalg.norm(up)
    right = np.cross(normal, up)
    a, b = (points - mean) @ right, (points - mean) @ up
    # On the glass's nearest point, so that curved glass does not come through the plane.
    front = ((points - mean) @ normal).max() + 0.001
    center = mean + right * (a.max() + a.min()) / 2 + up * (b.max() + b.min()) / 2 + normal * front
    outline = convex_hull(np.stack([a - (a.max() + a.min()) / 2, b - (b.max() + b.min()) / 2], axis=1))
    return center, normal, a.max() - a.min(), b.max() - b.min(), thin(outline, MAX_OUTLINE)


def build_mirrors(meshes, place, eye):
    """vehicle.json "mirrors" of the cockpit's MIRROR surfaces.

    Curved glass becomes its chord plane, `outline` its shape. LMU shows one camera's rear view
    on every mirror, wherever the glass points (some are screens): `aim` turns the reflection so
    the driver at `eye` sees straight back, the side mirrors a little outwards, and the centre
    one leaves out the car itself ("hideCar") like the roof camera it is on most of these cars."""
    entries = []
    for gmt in meshes:
        ids = [i for i, (name, _) in enumerate(gmt.materials) if name.upper() == MIRROR_MATERIAL]
        tris = gmt.tris[np.isin(gmt.face_mat, ids)]
        points = place(gmt.pos + gmt.pivot)
        for group in components(tris.tolist()):
            center, normal, width, height, outline = fit_plane(points[np.unique(tris[group])])
            if min(width, height) < MIN_MIRROR_SIZE:
                continue
            side = 0 if abs(center[0]) < 0.6 else int(np.sign(center[0]))
            back = np.array([0.16 * side, -0.05 if side else -0.02, -1.0])
            sight = (center - eye) / np.linalg.norm(center - eye)
            aim = back / np.linalg.norm(back) - sight
            aim /= np.linalg.norm(aim)
            entry = {
                "name": {0: "center", 1: "right", -1: "left"}[side],
                "position": [round(float(v), 3) for v in center],
                "normal": [round(float(v), 3) for v in normal],
                "aim": [round(float(v), 3) for v in aim],
                "size": [round(float(width), 3), round(float(height), 3)],
                "resolution": 512 if side else 1024,
                "outline": [[round(float(x), 3), round(float(y), 3)] for x, y in outline],
            }
            if side == 0:
                entry["hideCar"] = True
            entries.append((width * height, entry))
    count = {}
    for _, entry in sorted(entries, key=lambda e: -e[0]):
        name = entry["name"]  # a car can have a rear camera's screen and a glass mirror
        count[name] = count.get(name, 0) + 1
        if count[name] > 1:
            entry["name"] = f"{name} {count[name]}"
    return [entry for _, entry in entries]
