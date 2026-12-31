"""Shoots the menu and loading screen pictures of a project's circuits.

    python Tools/track_pictures.py [scene ...] [--editor <FoxEditor.exe>] [--only photo|map]

Every scene with an AI track (settings.ai.track), or the ones named, gets two aerial views
of the whole lap from the same camera:

    Assets/UI/Levels/<scene>.jpg       the level as it looks in the game, the lap marked by a line
    Assets/UI/Levels/<scene>_map.jpg   a stylized map: its ground and buildings in dark clay,
                                       the lap as a glowing ribbon

Assets/Scripts/UI/LapPaths.lua gets the lap in the map's pixels, for the lights that race along it.
Game/Levels.lua lists the pictures and the lap length this prints. Needs numpy and Pillow, a
built editor and the track's imported meshes.

The editor runs on a scratch project (build/TrackPictures) whose scenes are copies without
cars and scripts; the map's scene repaints the track's own glTF files by surface.
"""

import argparse
import base64
import io
import json
import math
import os
import re
import subprocess
import time
import urllib.request
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parent.parent
PORT = 47823
SIZE = (1920, 1080)
FOV = 30.0          # vertical, degrees
FIT_ASPECT = 1.45   # the lap stays inside the middle of the picture: the menu crops the sides
FIT = 0.86          # share of that frame the lap fills

# Linear colour of the plain laid around a level whose ground ends within sight.
PLAINS = {"delhi": (0.043, 0.062, 0.013), "istanbulpark": (0.105, 0.078, 0.020)}
HAZE = np.array([0.70, 0.75, 0.78])  # sRGB

# Linear greys of the map by collision material; the picture's grade darkens them.
SURFACES = {"tarmac": 0.10, "tarmac_runoff": 0.17, "tarmac_painted": 0.17, "marking": 0.17, "rumble": 0.25,
            "rumble_offtrack": 0.25, "sausage": 0.25, "gravel": 0.075, "astroturf": 0.06, "grass": 0.045,
            "wall": None}  # invisible in the game
GROUND, BUILDING = 0.04, 0.24
# Scenery the map leaves out: plants, people, cloth and thin things that only make noise.
CLUTTER = re.compile(r"tree|bush|hedge|leaf|bark|^sp?t_|spt_|flag|crowd|banner|advert|fence|wire|railing|cone|"
                     r"catcam|people|decal|glass|glazing|cloth|board|livery|jumbotron|skid", re.I)

NIGHT = np.array([0.030, 0.034, 0.042])  # sRGB of the empty map
RIBBON = np.array([1.0, 0.80, 0.02])  # sRGB; Game/LoadingScreen.lua fades its racing lights into it
PATH_POINTS = 360


# Track ----------------------------------------------------------------------------

def lap_points(project, scene):
    track = (scene.get("settings", {}).get("ai") or {}).get("track")
    return np.array(json.loads((project / track).read_text(encoding="utf-8"))["main"]["points"], float) if track else None


def resample(points, count):
    loop = np.vstack([points, points[:1]])
    s = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(loop, axis=0), axis=1))])
    at = np.linspace(0, s[-1], count, endpoint=False)
    return np.stack([np.interp(at, s, loop[:, i]) for i in range(3)], 1), s[-1]


def camera_axes(azimuth, pitch):
    a, p = math.radians(azimuth), math.radians(pitch)
    back = np.array([math.sin(a) * math.cos(p), math.sin(p), math.cos(a) * math.cos(p)])
    right = np.array([-math.cos(a), 0.0, math.sin(a)])
    return right, np.cross(-back, right), back


def frame_lap(points, azimuth, pitch):
    """Eye and target of the closest view that holds the whole lap, centred."""
    right, up, back = camera_axes(azimuth, pitch)
    tan = math.tan(math.radians(FOV / 2))
    target, distance = points.mean(0), 1000.0
    for _ in range(60):
        rel = points - (target + back * distance)
        depth = -(rel @ back)
        x, y = rel @ right / depth / (tan * FIT_ASPECT), rel @ up / depth / tan
        target = target + (right * (x.max() + x.min()) * FIT_ASPECT + up * (y.max() + y.min())) / 2 * tan * distance
        distance *= 0.5 + 0.5 * max(np.ptp(x), np.ptp(y)) / (2 * FIT)
    return target + back * distance, target


def default_view(points, scene):
    flat = points[:, [0, 2]] - points[:, [0, 2]].mean(0)
    axis = np.linalg.eigh(flat.T @ flat)[1][:, 1]
    across = math.degrees(math.atan2(-axis[1], axis[0]))
    sun = next((e["components"]["directionalLight"].get("azimuth", 0.0) for e in scene["entities"]
                if "directionalLight" in e.get("components", {})), 0.0)
    return max((across, across + 180), key=lambda a: math.cos(math.radians(a - sun))), 40.0


# Scratch project --------------------------------------------------------------------

def link(path, target):
    if not path.exists():
        import _winapi
        _winapi.CreateJunction(str(target.resolve()), str(path))


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value), encoding="utf-8")


def entity(index, name, components):
    return {"id": f"{index:016x}", "name": name, "components": components}


def photo_scene(work, name, scene, points, eye):
    scene = json.loads(json.dumps(scene))
    scene["settings"].pop("reflectionProbes", None)
    scene["entities"] = [e for e in scene["entities"]
                         if e.get("actor", "Actors/Block.lua").endswith("Actors/Block.lua")]
    for e in scene["entities"]:
        if "camera" in e.get("components", {}):
            e["components"]["camera"].update(eye=list(eye), nearZ=2.0, farZ=40000)
        if "planeRenderer" in e.get("components", {}):  # the floor of a level of boxes
            e["components"]["planeRenderer"].update(halfSizeX=20000.0, halfSizeZ=20000.0)
    if name in PLAINS:
        scene["settings"].pop("farSunShadow", None)  # stretched over the plain it would only smear
        floor = scene["settings"]["physics"]["floor"]["max"][1]
        write_mesh(work / "Assets" / "Maps" / name / "plain.gltf", [plain(points, floor - 0.5, flat(PLAINS[name]))])
        scene["entities"].append(entity(0xffff, "plain", {
            "meshRenderer": {"mesh": f"Assets/Maps/{name}/plain.gltf", "castShadows": False, "receiveShadows": True}}))
    return scene


def flat(colour):
    """Material of one linear colour; the engine takes colours from textures only."""
    return {"doubleSided": True, "colour": tuple(colour)}


def grey(value):
    return flat((value, value, value))


def write_gltf(path, gltf):
    """Writes a glTF whose materials are flat()s, with their textures beside it."""
    gltf["textures"], gltf["images"] = [], []
    for i, material in enumerate(gltf["materials"]):
        srgb = tuple(round(255 * (c * 12.92 if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055)) for c in material["colour"])
        name = "flat_%02x%02x%02x.png" % srgb
        path.parent.mkdir(parents=True, exist_ok=True)
        if not (path.parent / name).exists():
            Image.new("RGB", (4, 4), srgb).save(path.parent / name)
        gltf["images"].append({"uri": name})
        gltf["textures"].append({"source": i})
        gltf["materials"][i] = {"name": name, "doubleSided": True, "pbrMetallicRoughness": {
            "baseColorTexture": {"index": i}, "metallicFactor": 0, "roughnessFactor": 0.95}}
    write(path, gltf)


def repaint(source, target):
    """A copy of a track glTF in clay, reading the original's buffers. False when nothing is left of it."""
    gltf = json.loads(source.read_text(encoding="utf-8"))
    names, shades = [m["name"] for m in gltf["materials"]], {}
    collision, scenery = source.stem == "collision", source.stem.startswith("scenery")

    def shade(index):
        name, material = names[index], gltf["materials"][index]
        fox = material.get("extras", {}).get("fox", {})
        if collision:
            return SURFACES.get(name.removeprefix("collision_"), GROUND)
        if fox.get("billboard") or fox.get("decal") or material.get("alphaMode") == "BLEND" or CLUTTER.search(name):
            return None
        if scenery and material.get("alphaMode") == "MASK" and not re.search("building|grandstand|tower", name):
            return None
        return BUILDING if scenery else GROUND

    materials = []
    for mesh in gltf["meshes"]:
        kept = []
        for primitive in mesh["primitives"]:
            value = shade(primitive["material"])
            if value is None:
                continue
            if value not in shades:
                shades[value] = len(materials)
                materials.append(grey(value))
            kept.append(dict(primitive, material=shades[value], attributes={
                k: v for k, v in primitive["attributes"].items() if k in ("POSITION", "NORMAL")}))
        mesh["primitives"] = kept
    # A mesh cannot be empty, so whole meshes go with the nodes that place them.
    keep = {i: n for n, i in enumerate(i for i, m in enumerate(gltf["meshes"]) if m["primitives"])}
    if not keep:
        return False
    gltf["meshes"] = [gltf["meshes"][i] for i in keep]
    for node in gltf.get("nodes", []):
        if "mesh" in node:
            if node["mesh"] in keep:
                node["mesh"] = keep[node["mesh"]]
            else:
                del node["mesh"]
                node.pop("extensions", None)
    gltf["materials"] = materials
    gltf.pop("samplers", None)
    instancing = "EXT_mesh_gpu_instancing"
    used = instancing in gltf.get("extensionsUsed", [])
    for key in ("extensionsUsed", "extensionsRequired"):
        gltf.pop(key, None)
    if used:
        gltf["extensionsUsed"] = [instancing]
    for buffer in gltf["buffers"]:
        buffer["uri"] = os.path.relpath(source.parent / buffer["uri"], target.parent).replace("\\", "/")
    write_gltf(target, gltf)
    return True


def strip(points, width, height, below):
    """Vertices and triangles of a slab along the closed lap: top `height` m above it, sides down to `below`."""
    ahead = np.roll(points, -1, 0) - np.roll(points, 1, 0)
    side = np.stack([ahead[:, 2], np.zeros(len(points)), -ahead[:, 0]], 1)
    side *= width / 2 / np.linalg.norm(side, axis=1, keepdims=True)
    up = np.array([0, 1.0, 0])
    rings = [points - side + up * below, points - side + up * height, points + side + up * height, points + side + up * below]
    count = len(points)
    i, j = np.arange(count), np.roll(np.arange(count), -1)
    # One list per slab side, so sides do not share smoothed normals.
    parts = []
    for a in range(3):
        parts.append((np.vstack([rings[a], rings[a + 1]]),
                      np.stack([i, j, i + count, j, j + count, i + count], 1).reshape(-1, 3)))
    return parts


def write_mesh(path, parts):
    """glTF of (positions, triangles, material) parts in engine space, whose Z glTF mirrors."""
    blob, views, accessors, primitives, materials = b"", [], [], [], []
    for positions, triangles, material in parts:
        positions = np.asarray(positions, np.float32) * np.array([1, 1, -1], np.float32)
        triangles = triangles[:, ::-1]
        normals = np.zeros_like(positions)
        corner = positions[triangles]
        face = np.cross(corner[:, 1] - corner[:, 0], corner[:, 2] - corner[:, 0])
        for k in range(3):
            np.add.at(normals, triangles[:, k], face)
        normals /= np.maximum(np.linalg.norm(normals, axis=1, keepdims=True), 1e-9)
        first = len(accessors)
        for array, kind, component in ((positions, "VEC3", 5126), (normals.astype(np.float32), "VEC3", 5126),
                                       (triangles.astype(np.uint32).reshape(-1), "SCALAR", 5125)):
            data = array.tobytes()
            views.append({"buffer": 0, "byteOffset": len(blob), "byteLength": len(data)})
            accessors.append({"bufferView": len(views) - 1, "componentType": component, "count": len(array), "type": kind})
            blob += data
        accessors[first].update(min=positions.min(0).tolist(), max=positions.max(0).tolist())
        primitives.append({"attributes": {"POSITION": first, "NORMAL": first + 1}, "indices": first + 2, "material": len(materials)})
        materials.append(material)
    write_gltf(path, {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
                 "meshes": [{"primitives": primitives}], "materials": materials, "accessors": accessors, "bufferViews": views,
                 "buffers": [{"byteLength": len(blob), "uri": "data:application/octet-stream;base64," + base64.b64encode(blob).decode()}]})


def plain(points, y, material):
    low, high = points.min(0) - 20000, points.max(0) + 20000
    corners = [[low[0], y, low[2]], [low[0], y, high[2]], [high[0], y, high[2]], [high[0], y, low[2]]]
    return np.array(corners), np.array([[0, 1, 2], [0, 2, 3]]), material


def ribbon_width(points):
    return max(14.0, 0.0095 * np.ptp(points[:, [0, 2]], axis=0).max())


def boxes(scene):
    """The level's block actors (a track built from boxes) as clay boxes, without its roads and markings."""
    corners = np.array([[x, y, z] for x in (-.5, .5) for y in (-.5, .5) for z in (-.5, .5)])
    quads = [(0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)]
    positions, triangles = [], []
    for e in scene["entities"]:
        if not e.get("actor", "").endswith("Actors/Block.lua"):
            continue
        size = next((v["size"] for v in e.get("components", {}).values() if isinstance(v, dict) and "size" in v), None)
        size = size or e.get("properties", {}).get("size")
        if not size or size[1] < 0.5:
            continue
        place = e["components"]["transform"]
        yaw = math.radians(place.get("rotationDegrees", [0, 0, 0])[1])
        box = corners * size
        turned = np.stack([box[:, 0] * math.cos(yaw) + box[:, 2] * math.sin(yaw), box[:, 1],
                           box[:, 2] * math.cos(yaw) - box[:, 0] * math.sin(yaw)], 1) + place["position"]
        for q in quads:
            base = len(positions)
            positions += [turned[c] for c in q]
            triangles += [[base, base + 1, base + 2], [base, base + 2, base + 3]]
    return [(np.array(positions), np.array(triangles), grey(BUILDING))] if positions else []


def map_scene(work, project, name, scene, points, eye, sun_azimuth):
    folder = work / "Assets" / "Maps" / name
    meshes = []
    for path in sorted({e["components"]["meshRenderer"]["mesh"] for e in scene["entities"]
                        if "meshRenderer" in e.get("components", {})}):
        source = project / path
        if source.suffix == ".gltf" and not source.stem.startswith("crowd"):
            if repaint(source, folder / source.name):
                meshes.append((source.name, source.stem))
    if not meshes:  # a track of boxes on a floor
        parts, (dense, _) = [plain(points, points[:, 1].min() - 0.05, grey(GROUND))], resample(points, 3000)
        for positions, triangles in strip(dense, ribbon_width(points) * 3.2, 0.3, -1.0):
            parts.append((positions, triangles, grey(SURFACES["tarmac_runoff"])))
        write_mesh(folder / "boxes.gltf", parts + boxes(scene))
        meshes.append(("boxes.gltf", "boxes"))
    entities = [
        entity(1, "Main Camera", {"camera": {"eye": list(eye), "yaw": 0, "pitch": -40, "nearZ": 2.0, "farZ": 60000}}),
        entity(2, "Sun", {"directionalLight": {"elevation": 32.0, "azimuth": sun_azimuth, "intensity": 2.6, "color": [1, 1, 1]}})]
    for i, (file, stem) in enumerate(meshes):
        # The visual ground reaches further than the collision mesh and lies under it.
        drop = -0.6 if stem.startswith("ground") else 0.0
        entities.append(entity(3 + i, stem, {
            "transform": {"position": [0, drop, 0]},
            "meshRenderer": {"mesh": f"Assets/Maps/{name}/{file}", "castShadows": True, "receiveShadows": True}}))
    return {"format": "FoxLevel", "version": 2, "name": name, "entities": entities,
            "settings": {"environment": {"iblIntensity": 1.0, "diffuseIBLSaturation": 0.0, "skyMode": "procedural"},
                         "physics": {"gravity": True}, "farSunShadow": {}}}


# Editor -----------------------------------------------------------------------------

class Editor:
    def __init__(self, exe, project):
        self.process = subprocess.Popen([str(exe), "--project", str(project), "--mcp-port", str(PORT)], cwd=project,
                                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.session = None
        for _ in range(120):
            try:
                self.rpc("initialize", {"protocolVersion": "2025-03-26", "capabilities": {},
                                        "clientInfo": {"name": "track_pictures", "version": "1"}})
                return
            except OSError:
                if self.process.poll() is not None:
                    raise SystemExit("the editor closed while starting")
                time.sleep(1)
        raise SystemExit("the editor does not answer")

    def rpc(self, method, params):
        headers = {"Content-Type": "application/json", "Accept": "application/json, text/event-stream"}
        if self.session:
            headers["Mcp-Session-Id"] = self.session
        body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": method, "params": params}).encode()
        with urllib.request.urlopen(urllib.request.Request(f"http://127.0.0.1:{PORT}/mcp", body, headers), timeout=1800) as r:
            self.session = r.headers.get("Mcp-Session-Id", self.session)
            return json.loads(r.read())

    def call(self, tool, **arguments):
        reply = self.rpc("tools/call", {"name": tool, "arguments": arguments})
        result = reply.get("result")
        if result is None or result.get("isError"):
            raise RuntimeError(f"{tool}: {reply.get('error') or result['content'][0].get('text')}")
        return result["content"]

    def shoot(self, scene, eye, target):
        self.call("open_scene", path=scene, discard_changes=True)
        self.call("set_view_options", immersive=True, game_view=True, realtime=True, show_stats=False)
        self.call("set_camera", eye=list(eye), target=list(target), fov_deg=FOV)
        time.sleep(12)  # textures, shadow caches, exposure and the temporal filters settle
        image = next(c for c in self.call("screenshot", target="viewport", max_width=0) if c["type"] == "image")
        return Image.open(io.BytesIO(base64.b64decode(image["data"]))).convert("RGB")

    def close(self):
        self.process.kill()
        self.process.wait()


# Pictures ---------------------------------------------------------------------------

def crop(image):
    w, h = image.size
    width = min(w, round(h * SIZE[0] / SIZE[1]))
    height = round(width * SIZE[1] / SIZE[0])
    x, y = (w - width) // 2, (h - height) // 2
    return image.crop((x, y, x + width, y + height)).resize(SIZE, Image.LANCZOS)


def blur(channel, radius):
    image = Image.fromarray(np.uint8(np.clip(channel, 0, 1) * 255))
    return np.asarray(image.filter(ImageFilter.GaussianBlur(radius)), float) / 255


def project(points, eye, axes, scale):
    """Pixels of points in a picture `scale` times SIZE, their depth, and pixels per metre there."""
    right, up, back = axes
    focal = SIZE[1] * scale / 2 / math.tan(math.radians(FOV / 2))
    rel = points - eye
    depth = -(rel @ back)
    return SIZE[0] * scale / 2 + focal * (rel @ right) / depth, SIZE[1] * scale / 2 - focal * (rel @ up) / depth, focal / depth


def remoteness(points, eye, axes):
    """Distance of the ground under each pixel from the lap's middle; 1 = its furthest point."""
    right, up, back = axes
    tan = math.tan(math.radians(FOV / 2))
    ny, nx = np.meshgrid(1 - (np.arange(SIZE[1]) + 0.5) / SIZE[1] * 2, (np.arange(SIZE[0]) + 0.5) / SIZE[0] * 2 - 1, indexing="ij")
    ray = -back + (nx * tan * SIZE[0] / SIZE[1])[..., None] * right + (ny * tan)[..., None] * up
    middle, reach = points.mean(0), np.linalg.norm(points - points.mean(0), axis=1).max()
    t = np.where(ray[..., 1] < -1e-3, (middle[1] - eye[1]) / np.minimum(ray[..., 1], -1e-3), 1e9)
    return np.linalg.norm((eye + ray * t[..., None])[..., [0, 2]] - middle[[0, 2]], axis=-1) / reach


def grade_photo(image, points, eye, axes):
    """Haze in the distance and a thin line along the lap."""
    out = np.asarray(image, float) / 255
    haze = 0.75 * np.clip((remoteness(points, eye, axes) - 1.2) / 2.2, 0, 1)[..., None]
    out = out * (1 - haze) + HAZE * haze
    x, y, _ = project(resample(points, 1600)[0], eye, axes, 2)
    line = Image.new("L", (SIZE[0] * 2, SIZE[1] * 2))
    ImageDraw.Draw(line).line([*zip(x, y), (x[0], y[0]), (x[1], y[1])], fill=255, width=9, joint="curve")
    line = np.asarray(line.resize(SIZE, Image.LANCZOS), float)[..., None] / 255
    shadow = blur(line[..., 0], 5)[..., None]
    out = out * (1 - 0.45 * shadow * (1 - line))
    out = out * (1 - 0.9 * line) + 0.9 * line
    return Image.fromarray(np.uint8(np.clip(out, 0, 1) * 255))


def draw_ribbon(points, eye, axes):
    """How much of each pixel the lap and its side cover."""
    scale = 2
    dense, _ = resample(points, 1600)
    x, y, metre = project(dense, eye, axes, scale)
    width = ribbon_width(points) * metre
    layers = [Image.new("L", (SIZE[0] * scale, SIZE[1] * scale)) for _ in range(2)]
    top, side = (ImageDraw.Draw(layer) for layer in layers)
    for i in range(len(dense)):
        j = (i + 1) % len(dense)
        half = width[i] / 2
        for draw, dy in ((top, 0), (side, width[i] * 0.45)):
            draw.line((x[i], y[i] + dy, x[j], y[j] + dy), fill=255, width=max(1, round(half * 2)))
            draw.ellipse((x[i] - half, y[i] + dy - half, x[i] + half, y[i] + dy + half), fill=255)
    small = [np.asarray(layer.resize(SIZE, Image.LANCZOS), float) / 255 for layer in layers]
    return small[0][..., None], np.maximum(small[1] - small[0], 0)[..., None]


def grade_map(image, points, eye, axes):
    """The clay picture becomes a dark map fading into the night, with the lap as its light."""
    rgb = np.asarray(image, float) / 255
    light = np.where(rgb <= 0.04045, rgb / 12.92, ((rgb + 0.055) / 1.055) ** 2.4) @ np.array([0.2126, 0.7152, 0.0722])
    light *= GROUND / np.median(light)  # most of every picture is ground

    fade = np.clip((remoteness(points, eye, axes) - 0.8) / 1.6, 0, 1)[..., None] ** 0.8

    clay = NIGHT + np.minimum(2.3 * light ** 1.05, 0.7)[..., None] * np.array([0.92, 0.97, 1.06])
    out = clay * (1 - fade) + NIGHT * fade
    top, side = draw_ribbon(points, eye, axes)
    out = out + RIBBON * sum(gain * blur(top[..., 0], radius) for gain, radius in ((0.40, 8), (0.36, 30), (0.34, 90)))[..., None]
    out = out * (1 - side) + RIBBON * 0.38 * side
    out = out * (1 - top) + RIBBON * top
    return Image.fromarray(np.uint8(np.clip(out, 0, 1) * 255))


def lap_path(points, eye, axes):
    """x, y and ribbon width in picture pixels at even steps along the lap."""
    x, y, metre = project(resample(points, PATH_POINTS)[0], eye, axes, 1)
    return [f"{v:.1f}" for row in zip(x, y, ribbon_width(points) * metre) for v in row]


def write_paths(path, paths):
    """One line per circuit; those not shot now keep theirs."""
    lines = path.read_text(encoding="utf-8").splitlines() if path.exists() else []
    kept = {line.split()[0]: line for line in lines if line.startswith("    ")}
    kept.update((name, f"    {name} = {{ {', '.join(values)} }},") for name, values in paths.items())
    path.write_text("-- Generated by Tools/track_pictures.py: every circuit's lap on its loading screen map, as\n"
                    f"-- x, y, width in pixels of the {SIZE[0]}x{SIZE[1]} picture at even steps along it.\n\nreturn {{\n"
                    + "\n".join(kept[name] for name in sorted(kept)) + "\n}\n", encoding="utf-8", newline="\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("scenes", nargs="*", help="scene names; default: every scene of the project with an AI track")
    parser.add_argument("--project", type=Path, default=ROOT / "Projects" / "Showcase")
    parser.add_argument("--editor", type=Path, default=ROOT / "build" / "Editor" / "Release" / "FoxEditor.exe")
    parser.add_argument("--only", choices=("photo", "map"))
    args = parser.parse_args()

    project, work = args.project.resolve(), ROOT / "build" / "TrackPictures"
    (work / "Assets" / "Scenes").mkdir(parents=True, exist_ok=True)
    for name in ("Tracks", "Scripts", "Textures", "Physics", "AI"):
        if (project / "Assets" / name).exists():
            link(work / "Assets" / name, project / "Assets" / name)

    names = args.scenes or sorted(p.stem for p in (project / "Assets" / "Scenes").glob("*.json"))
    shots = []
    for name in names:
        scene = json.loads((project / "Assets" / "Scenes" / f"{name}.json").read_text(encoding="utf-8"))
        points = lap_points(project, scene)
        if points is None:
            if args.scenes:
                raise SystemExit(f"{name} has no AI track (settings.ai.track)")
            continue
        azimuth, pitch = default_view(points, scene)
        eye, target = frame_lap(points, azimuth, pitch)
        axes = camera_axes(azimuth, pitch)
        if args.only != "map":
            write(work / "Assets" / "Scenes" / f"{name}.json", photo_scene(work, name, scene, points, eye))
            shots.append((name, name, points, eye, target, axes))
        if args.only != "photo":
            write(work / "Assets" / "Scenes" / f"{name}_map.json",
                  map_scene(work, project, name, scene, points, eye, azimuth + 60))
            shots.append((name, f"{name}_map", points, eye, target, axes))
    if not shots:
        raise SystemExit("no scene with an AI track")
    write(work / "Assets" / "Scenes" / "empty.json", {
        "format": "FoxLevel", "version": 2, "name": "Empty", "settings": {},
        "entities": [entity(1, "Main Camera", {"camera": {"eye": [0, 2, 0], "yaw": 0, "pitch": 0, "nearZ": 0.1, "farZ": 1000}})]})
    write(work / "project.json", {"name": "Track Pictures", "startupScene": "Assets/Scenes/empty.json", "scenes": []})

    write_paths(project / "Assets" / "Scripts" / "UI" / "LapPaths.lua",
                {name: lap_path(points, eye, axes) for name, _, points, eye, _, axes in shots})
    pictures = project / "Assets" / "UI" / "Levels"
    pictures.mkdir(parents=True, exist_ok=True)
    editor = Editor(args.editor.resolve(), work)
    try:
        for name, scene, points, eye, target, axes in shots:
            image = crop(editor.shoot(f"Assets/Scenes/{scene}.json", eye, target))
            image = (grade_photo if scene == name else grade_map)(image, points, eye, axes)
            image.save(pictures / f"{scene}.jpg", quality=90)
            print(f"{scene}.jpg, lap {resample(points, 10)[1]:.0f} m", flush=True)
    finally:
        editor.close()


if __name__ == "__main__":
    main()
