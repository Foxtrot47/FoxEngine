"""Import a Le Mans Ultimate car (rFactor 2 gMotor assets) as FoxEngine vehicle visuals.

Usage:
    python Tools/External/LMU/import_lmu_vehicle.py <raw_dir> <livery.veh> [--out DIR]
        [--view-distance M] [--max-texture-size N]

<raw_dir> is the directory of files extracted from the car's .mas archives
(GMT meshes, .gen, .veh, material .json, DDS textures).

Outputs (default Projects/Showcase/Assets/Vehicles/Porsche911GT3R/):
    body.gltf/.bin                 chassis, bodywork, glass, cockpit and driver
    wheel_{fl,fr,rl,rr}.gltf/.bin  tire, rim and brake disc; spin with the wheel
    spindle_{fl,fr,rl,rr}.gltf/.bin  brake caliper; steers but does not spin
    lamps_{head,tail,brake}.gltf/.bin  headlight, tail-light and brake-light glow meshes
                                   (BLEND materials; see "Lamps")
    textures/*.dds                 BC-compressed, full mip chains
    layout.json                    wheel centers/radii, body bounds, collision hull

    The summary ends with a ready-to-paste vehicle.json "lights" snippet in engine
    space and each lamp group's engine-space bounds.

Pipeline:
    .veh  -> livery, .gen file and its GenString token substitutions
    .gen  -> instance tree; per instance the <MAX>-detail meshes whose LOD range
             contains --view-distance (default 3 m: the exterior LODs, past the
             2 m cockpit-only meshes), excluding Render=False shadow/SDF proxies.
             Instances are classified by name: <LF|RF|LR|RR>TIRE -> wheel,
             ...SPINDLE -> spindle, HLIGHT* -> head lamp, BLIGHT* -> brake lamp,
             everything else -> body. Motion-blur rims and displays are skipped.
    .gmt  -> geometry, plus each mesh's pivot (header 0x114): wheel parts are
             authored around their wheel center, which is where the game puts
             them, so the pivots are the wheel positions.
    material .json + livery -> glTF 2.0 metallic-roughness materials. LMU's
             shaders are baked down to what the engine renders: one UV set,
             base color, tangent-space normal map, packed metallic-roughness
             (glTF layout: G = roughness, B = metallic), alpha mode. LMU's
             metalRough maps (R = metallic, G = roughness) are repacked with the
             material's Metallic/Roughness adjust applied (0.5 = neutral).
             Tiled detail layers (UV_Scale != 1), second-UV-set AO and
             missing shared textures become constant values.
    WCCARBODY (livery) -> livery base color; metallic-roughness baked from the
             livery's region mask (R/G/B/black/white/alpha) and the paint
             finishes the livery JSON selects for each region.

Lamps:
    The HLIGHT*/BLIGHT* glow meshes are LMU additive-glow quads (HLGLO_*, BLGLO_*
    materials) already in car space (pivot 0). Their textures hold the glow shape
    in the alpha channel (the RGB is an unrelated paint/tint layer, and the
    headlight atlas samples flat texels), and the LMU shader tints them at runtime,
    so the colour is the lamp's "color" in vehicle.json and the bake is white.
    Each lamp group gets one BLEND material: base color RGB black with alpha = glow
    mask, emissiveTexture = mask (stored as sRGB DDS), metallic 0, roughness 1, so
    the lamp only adds light through its emission. The engine scales the emissive
    by the lamp's intensity and skips the part at 0. The glow textures have state
    frames (see LAMP_FRAMES). The nameless part of the Porsche's BLGLO_DS is the
    BLGLO_992_TLIGHTS tail bar (the material reader loses that record): it becomes
    the "tail" lamp group. Other empty-name materials stay skipped. The .gen's
    Light= blocks (Headlight*, TailLight) are printed in engine space for vehicle.json.

Frames:
    GMT: left-handed, Y up, +X left, +Z rear.
    glTF out: right-handed, Y up, +X right, -Z forward, origin on the ground
              plane midway between the axles: (-x, y, z - zmid).
    Engine (Assimp ConvertToLeftHanded negates Z): +X right, +Z forward;
              layout.json uses this space.
    The X mirror converts GMT's clockwise winding to glTF's counter-clockwise.

Textures reference DDS files directly (MSFT_texture_dds, no PNG fallback);
MaterialTexturePath resolves them as <dir>/textures/<stem>.dds.

Shared GMT/material/texture/glTF code lives in lmu_assets.py.
"""

import argparse
import json
import re
from pathlib import Path

import numpy as np

from lmu_assets import (REPO_ROOT, Material, MaterialBuilder, Primitive, RawDir, Gmt, TextureSlot,
                        TextureWriter, linear_to_srgb, load_rgba, rounded, strip_comment, write_gltf)

DEFAULT_OUT = REPO_ROOT / "Projects" / "Showcase" / "Assets" / "Vehicles" / "Porsche911GT3R"

WHEELS = ("fl", "fr", "rl", "rr")
WHEEL_PREFIX = {"LF": "fl", "RF": "fr", "LR": "rl", "RR": "rr"}
GMT_TO_GLTF = np.array([-1.0, 1.0, 1.0])  # X mirror; see "Frames" above

# Remaining opacity of the exterior glass tint (see VehicleMaterialBuilder._clear_glass).
GLASS_TINT_SCALE = 0.2

# Instances whose meshes are not part of the static car.
SKIP_INSTANCES = {"DISPLAYPANEL_992"}
SKIP_MESH = re.compile(r"RIM_?BLUR", re.I)

# Lamp glow instances -> lamp group.
LAMP_INSTANCES = {"HLIGHTDS": "head", "HLIGHTPS": "head", "BLIGHTDS": "brake", "BLIGHTPS": "brake"}
# The Porsche's BLGLO meshes carry a second material, BLGLO_992_TLIGHTS (the full-width tail
# light bar); the GMT material reader returns it with an empty name, so an empty-name part of
# a BLIGHT* mesh is the tail bar. The BLIGHT* meshes are the "brake" group.
TAIL_SOURCE_KIND = "brake"
# The glow textures have state frames (<stem>00, 01, 02). Per texture stem (upper case) and lamp
# kind: (frame suffix, alpha the mask is normalised by; None = the frame's own peak). Tail and
# brake share a reference so the tail state stays dimmer.
#   BLGLO_992_ (Porsche): _00 the dim tail state (alpha <= 0.17: the bar only), _02 the brake state
#     (the bar at about half alpha plus the corner lamps at about 0.85).
#   F488_LightGlow_ALBA_ (Ferrari, one atlas for every lamp): _01 the headlights on (squares and
#     circles), _00 the dim tail ring (alpha <= 0.07), _02 the bright brake ring (alpha <= 0.33).
LAMP_FRAMES = {
    "BLGLO_992_": {"tail": ("00", 0.87), "brake": ("02", 0.87)},
    "F488_LIGHTGLOW_ALBA_": {"head": ("01", None), "tail": ("00", 0.33), "brake": ("02", 0.33)},
}
# Glow material -> its texture, for BLIGHT* quads that serve both the tail and the brake lamp
# (the GMT material reader can return such a record as "A" without textures).
LAMP_SHARED_MATERIALS = {"F488GTE_LIGHTGLOW": "F488_LightGlow_ALBA_.DDS"}

# Materials rendered by dynamic or emissive-only shaders (glows, displays).
SKIP_MATERIALS = {
    "?", "", "BLGLO_992_BRAKES", "HLGLO_992_Y", "DISCGLOW", "DISPLAYPANELBG_992",
    "992GT3-24_HUD", "992GT3-24_HUDDATA", "992GT3-24_FLAGBG", "992GT3-24_MIRROROVERLAY",
    "992GT3-24_MIRROR_DIRT", "992GT3-24_DECALS_EM", "WCSWHEEL",
    "F488GTE_LIGHTGLOW", "F488GTE_EXTLED", "F488GTE_OVERLAY", "F488GTE_DISPLAYBG",
    "F488GTE_RTECH06",
}
SKIP_MATERIAL_RE = re.compile(
    r"(DISCGLOW|LIGHTGLOW|HLGLO|BLGLO|DISPLAYBG|DISPLAYPANEL|MIRROROVERLAY|MIRROR_DIRT|FLAGBG|EXTLED|_HUD\b|_HUDDATA\b)",
    re.I,
)

# Constant materials: shared textures that are not in the car archives
# (CommonMaps), or shaders with no texture worth keeping.
# name -> (linear base color, roughness, metallic)
CONSTANT_MATERIALS = {
    "LM100_TIRE_GTE": ((0.030, 0.030, 0.030), 0.88, 0.0),
    "BRAKE_SET": ((0.20, 0.20, 0.21), 0.45, 0.8),
    "LMU_HARNESS": ((0.04, 0.05, 0.08), 0.85, 0.0),
    "MIRROR": ((0.90, 0.90, 0.90), 0.04, 1.0),
    "MIRROR_EXT": ((0.90, 0.90, 0.90), 0.04, 1.0),
    "WCEXTRA1": ((0.02, 0.02, 0.02), 0.75, 0.0),  # gloves (HRX_Black_Albr is shared)
    "WCEXTRA4": ((0.02, 0.02, 0.02), 0.75, 0.0),
    "LMU_BOOTS": ((0.02, 0.02, 0.02), 0.70, 0.0),
    "992GT3-24_PLASTIC_EM": ((0.03, 0.03, 0.03), 0.50, 0.0),  # backlit button caps
}

FINISH_ROUGHNESS = {"Shiny": 0.15, "Medium": 0.32, "Matte": 0.62}


# --------------------------------------------------------------------------- input files

def read_veh(path):
    keys = {}
    for line in path.read_text(encoding="latin-1").splitlines():
        m = re.match(r'(\w+)\s*=\s*"?([^"]*)"?', strip_comment(line))
        if m:
            keys.setdefault(m.group(1).lower(), m.group(2).strip())
    return keys


def read_gen(path, gen_string, view_distance):
    """(instance name, mesh file) of every rendered <MAX>-detail mesh whose
    LODIn..LODOut range contains `view_distance` (meters from the camera)."""
    parts, stack, pending = [], [], None
    for raw in path.read_text(encoding="latin-1").splitlines():
        line = strip_comment(raw)
        instance = re.match(r"Instance\s*=\s*(\S+)", line, re.I)
        if instance:
            pending = instance.group(1)
        elif line.startswith("{"):
            stack.append(pending or "?")
            pending = None
        elif line.startswith("}"):
            stack = stack[:-1]
        elif is_visible_mesh_line(line, view_distance):
            mesh = substitute_gen_string(mesh_file_of(line), gen_string)
            parts.append((stack[-1] if stack else "", mesh))
    return unique_by_mesh(parts)


def read_lights(path):
    """[(name, {key: values})] of the .gen's Light= blocks (Headlight*, TailLight;
    the cockpit light is not a car lamp). Values are tuples of floats; Type is a string."""
    lights, name = [], None
    for raw in path.read_text(encoding="latin-1").splitlines():
        line = strip_comment(raw)
        header = re.match(r"Light\s*=\s*(\w+)", line, re.I)
        if header:
            name = header.group(1)
        elif name and re.search(r"\bType\s*=", line, re.I):
            props = {"Type": re.search(r"Type\s*=\s*(\w+)", line, re.I).group(1)}
            for key, values in re.findall(r"(\w+)\s*=\s*\(([^)]*)\)", line):
                props[key] = tuple(float(v) for v in values.split(","))
            if not name.lower().startswith("cockpit"):
                lights.append((name, props))
            name = None
    return lights


def mesh_file_of(line):
    m = re.search(r"MeshFile\s*=\s*(\S+\.gmt)", line, re.I)
    return m.group(1) if m else None


def is_visible_mesh_line(line, view_distance):
    if not mesh_file_of(line):
        return False
    tag = re.match(r"<(\w+)>", line)
    if tag and tag.group(1).upper() != "MAX":
        return False
    if re.search(r"CollTarget\s*=\s*True|Render\s*=\s*False", line, re.I):
        return False
    lod_in = gen_number(line, "LODIn")
    lod_out = gen_number(line, "LODOut")
    return not (lod_in is not None and lod_in > view_distance) and \
        not (lod_out is not None and lod_out <= view_distance)


def gen_number(line, key):
    m = re.search(key + r"\s*=\s*\(\s*([\d.]+)", line, re.I)
    return float(m.group(1)) if m else None


def substitute_gen_string(mesh, gen_string):
    """Replace the .gen's <1>, <2>, ... placeholders with the livery's GenString tokens."""
    for i, token in enumerate(gen_string, start=1):
        mesh = mesh.replace(f"<{i}>", token)
    return mesh


def unique_by_mesh(parts):
    seen, unique = set(), []
    for inst, mesh in parts:
        if mesh.lower() not in seen:
            seen.add(mesh.lower())
            unique.append((inst, mesh))
    return unique


# --------------------------------------------------------------------------- materials

class VehicleMaterialBuilder(MaterialBuilder):
    """Adds the livery: WCCARBODY and the WC* driver, helmet, windshield and
    extra materials the .veh replaces."""

    def __init__(self, raw, textures, veh):
        super().__init__(raw, textures, CONSTANT_MATERIALS)
        self.livery = raw.texture(veh["defaultlivery"])
        if self.livery is None:
            raise FileNotFoundError(f"livery {veh['defaultlivery']} not found")
        self.livery_stem = self.livery.stem
        self.extras = {k: v for k, v in veh.items() if re.fullmatch(r"extra\d+", k)}

    def _override_texture(self, name):
        """Livery-specific replacement for a WC* material, following rFactor's naming."""
        suffix = {"WCDRIVER": "Driver", "WCHELMET": "Helmet", "WCWINDSHIELDOUT": "WindshieldOut",
                  "WCWINDSHIELDIN": "WindshieldIn"}.get(name)
        if suffix:
            return self.raw.texture(self.livery_stem + suffix)
        m = re.fullmatch(r"WCEXTRA(\d+)", name)
        if m:
            value = self.extras.get(f"extra{m.group(1)}", "")
            if value.startswith(":"):
                return self.raw.texture(value)
            if value.upper() == "PLATE":
                return self.raw.texture(self.livery_stem + "PLATE")
        return None

    def _json_base_color(self, mat, name, lmu):
        used = super()._json_base_color(mat, name, lmu)
        if name == "WCWINDSHIELDOUT" and used:
            self._clear_glass(mat, used)
        return used

    def _clear_glass(self, mat, source):
        """The exterior glass texture holds a ~47% opaque dark tint (and an opaque
        frit frame): right for the outside view, but this one mesh is also seen from
        the cockpit, where LMU draws a separate near-clear interior pane instead
        (P992_GT3_WindowsInt, visible within 2 m only). Keep the frame, thin the
        tint to a light one."""
        rgba = load_rgba(source)
        alpha = rgba[..., 3]
        rgba[..., 3] = np.where(alpha > 0.98, alpha, alpha * GLASS_TINT_SCALE)
        mat.base_color = TextureSlot(self.textures.encode(f"{mat.name}_alb.dds", rgba, "BC7_UNORM_SRGB"))

    def _build_special(self, mat, name):
        if name != "WCCARBODY":
            return False
        self._build_livery(mat)
        return True

    def _build_livery(self, mat):
        # L2IBLCARBODY: one full clearcoat over the paint, no albedo-alpha mask.
        mat.clearcoat_factor, mat.clearcoat_roughness = 1.0, 0.03
        mat.base_color = self.textures.copy(self.livery)
        region = self.raw.texture(self.livery_stem + "_region")
        selected = (self.raw.json(self.livery_stem) or {}).get("meta", {}).get("selectedMaterial", {})
        if region is None or not selected:
            self._solid_mr(mat, 0.3, 0.0)
            self.report.append("WCCARBODY: livery, no region mask")
            return
        rgba = load_rgba(region)
        r, g, b, a = (rgba[..., i] for i in range(4))
        white = np.minimum(np.minimum(r, g), b)
        weights = {"Red": r - white, "Green": g - white, "Blue": b - white, "White": white}
        weights["Black"] = np.clip(1.0 - sum(weights.values()), 0, 1)
        for key in weights:
            weights[key] = weights[key] * a
        weights["Alpha"] = 1.0 - a
        rough = np.zeros_like(r)
        metal = np.zeros_like(r)
        for key, w in weights.items():
            finish_rough, finish_metal = paint_finish(selected.get(key, "vinylHeavyMedium"))
            rough += w * finish_rough
            metal += w * finish_metal
        packed = np.stack([np.ones_like(r), rough, metal, np.ones_like(r)], axis=-1)
        mat.metal_rough = self.textures.encode(f"{mat.name}_mr.dds", packed)
        self.report.append(f"WCCARBODY: livery {self.livery.name}, region finishes {selected}")


class LampMaterials:
    """One BLEND glow material per lamp group (see "Lamps" in the module docstring)."""

    def __init__(self, raw, textures):
        self.raw = raw
        self.textures = textures
        self.cache = {}
        self.stem = ""  # texture stem of the last lamp mesh seen

    def get(self, kind, gmt_textures=None):
        if kind not in self.cache:
            if gmt_textures:
                self.stem = Path(gmt_textures[0]).stem
            if not self.stem:
                return None
            frame, reference = LAMP_FRAMES.get(self.stem.upper(), {}).get(kind, ("", None))
            name = self.stem + frame
            source = self.raw.texture(name)
            if source is None:
                base = re.sub(r"\d\d$", "", self.stem)
                suffixes = {"head": ("01", "00", ""), "tail": ("00", "01", ""), "brake": ("02", "01", "00", "")}[kind]
                for suf in suffixes:
                    source = self.raw.texture(base + suf)
                    if source is not None:
                        if reference is None and kind == "tail":
                            ref_src = self.raw.texture(base + "02")
                            if ref_src is not None:
                                reference = max(float(load_rgba(ref_src)[..., 3].max()), 1e-6)
                        break
            if source is None:
                return None
            self.cache[kind] = self._build(kind, source, reference)
        return self.cache[kind]

    def _build(self, kind, source, reference):
        rgba = load_rgba(source)
        mask = rgba[..., 3] / (reference or max(float(rgba[..., 3].max()), 1e-6))
        zero, one = np.zeros_like(mask), np.ones_like(mask)
        base = np.stack([zero, zero, zero, mask], axis=-1)
        emissive = np.concatenate([linear_to_srgb(np.repeat(mask[..., None], 3, axis=-1)).astype(np.float32),
                                   one[..., None]], axis=-1)
        mat = Material(f"lamp_{kind}")
        mat.alpha_mode = "BLEND"
        mat.base_color = TextureSlot(self.textures.encode(f"lamp_{kind}_alb.dds", base, "BC7_UNORM_SRGB"))
        mat.emissive = TextureSlot(self.textures.encode(f"lamp_{kind}_em.dds", emissive, "BC7_UNORM_SRGB"))
        mat.metal_rough = TextureSlot(self.textures.solid(f"lamp_{kind}_mr.dds", [255, 255, 0, 255]))
        return mat


def paint_finish(preset):
    """(roughness, metallic) of an LMU paint preset name such as vinylHeavyMatte,
    carPaintMetallicMedium or carbonFibreShinyStrong."""
    roughness = 0.15 if preset == "carPaint" else 0.32
    for finish, value in FINISH_ROUGHNESS.items():
        if finish in preset:
            roughness = value
    metallic = 0.6 if preset.startswith("carPaintMetallic") else 0.0
    return roughness, metallic


# --------------------------------------------------------------------------- layout

def hull_points(points, target=64, max_points=128):
    """Support points of `points` over Fibonacci-sphere directions (all lie on the convex hull)."""
    k = target
    while True:
        i = np.arange(k) + 0.5
        phi = np.arccos(1 - 2 * i / k)
        theta = np.pi * (1 + 5 ** 0.5) * i
        dirs = np.stack([np.cos(theta) * np.sin(phi), np.sin(theta) * np.sin(phi), np.cos(phi)], axis=1)
        idx = np.unique(np.argmax(points @ dirs.T, axis=0))
        if len(idx) >= target or k >= 16384:
            break
        k = int(k * 1.25)
    return points[idx[:max_points]]


# --------------------------------------------------------------------------- main

def classify(instance):
    """'body', ('wheel', key), ('spindle', key) or ('lamp', 'head' | 'brake')."""
    if instance.upper() in LAMP_INSTANCES:
        return ("lamp", LAMP_INSTANCES[instance.upper()])
    m = re.fullmatch(r"(LF|RF|LR|RR)(TIRE|SPINDLE)", instance.upper())
    if not m:
        return "body"
    return ("wheel" if m.group(2) == "TIRE" else "spindle", WHEEL_PREFIX[m.group(1)])


def read_hdv_ground_alignment(path):
    """(graphical_offset_y, front_rh, rear_rh) from an LMU .hdv file, so body
    and wheel geometry can be placed in engine ground-at-Y=0 space."""
    section = ""
    go_y = 0.0
    vals = {}
    for raw in path.read_text(encoding="latin-1").splitlines():
        line = strip_comment(raw).strip()
        if not line:
            continue
        if line.startswith("[") and line.endswith("]"):
            section = line[1:-1].strip().lower()
            continue
        if "=" not in line:
            continue
        k, v = (p.strip() for p in line.split("=", 1))
        kl = k.lower()
        if section == "general" and kl == "graphicaloffset":
            nums = [float(x) for x in re.findall(r"[+-]?[\d.eE+-]+", v)]
            if len(nums) >= 2:
                go_y = nums[1]
        elif section in ("frontleft", "rearleft") and kl in ("rideheightrange", "rideheightsetting"):
            vals[(section, kl)] = v

    def rh(sec):
        rng = [float(x) for x in re.findall(r"[+-]?[\d.eE+-]+", vals[(sec, "rideheightrange")])]
        idx = int(float(vals[(sec, "rideheightsetting")]))
        return rng[0] + rng[1] * idx

    return go_y, rh("frontleft"), rh("rearleft")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("raw", type=Path, help="directory of files extracted from the car's .mas archives")
    ap.add_argument("veh", help="livery .veh file name inside <raw>")
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--hdv", help="optional .hdv file inside <raw>; aligns body to ground Y=0 using GraphicalOffset and static ride heights")
    ap.add_argument("--view-distance", type=float, default=3.0)
    ap.add_argument("--max-texture-size", type=int, default=2048)
    args = ap.parse_args()

    raw = RawDir(args.raw)
    veh_path = raw.find(args.veh)
    if veh_path is None:
        raise SystemExit(f"{args.veh} not found in {args.raw}")
    veh = read_veh(veh_path)
    gen = raw.find(veh["graphics"])
    parts = read_gen(gen, veh.get("genstring", ""), args.view_distance)
    ground_align = read_hdv_ground_alignment(raw.find(args.hdv)) if args.hdv else None

    args.out.mkdir(parents=True, exist_ok=True)
    textures = TextureWriter(args.out, args.max_texture_size)
    builder = VehicleMaterialBuilder(raw, textures, veh)
    lamp_materials = LampMaterials(raw, textures)

    meshes = load_meshes(raw, parts)
    wheel_centers = symmetric_wheel_centers(meshes)
    z_mid = 0.5 * (wheel_centers["fl"][2] + wheel_centers["rl"][2])
    groups, tire_extent = build_primitives(meshes, wheel_centers, z_mid, builder, lamp_materials, ground_align)

    out_files = {}
    for group, prims in sorted(groups.items(), key=lambda kv: str(kv[0])):
        if not prims:
            continue
        stem = "body" if group == "body" else f"lamps_{group[1]}" if group[0] == "lamp" \
            else f"{group[0]}_{group[1]}"
        verts, tris = write_gltf(args.out / f"{stem}.gltf", stem, list(prims.values()),
                                 "FoxEngine Tools/import_lmu_vehicle.py")
        out_files[stem] = (verts, tris, len(prims))

    layout = build_layout(groups, tire_extent, wheel_centers, z_mid, ground_align)
    (args.out / "layout.json").write_text(json.dumps(layout, indent=2), encoding="ascii")
    textures.cleanup()
    print_summary(args.out, veh_path, veh, builder, textures, out_files, layout)
    print_lamps(groups, read_lights(gen), z_mid)


def load_meshes(raw, parts):
    """[(group, Gmt)] for the static car's .gen parts."""
    meshes = []
    for instance, mesh_file in parts:
        if instance in SKIP_INSTANCES or SKIP_MESH.search(mesh_file):
            continue
        path = raw.find(mesh_file)
        if path is None:
            print(f"warning: {mesh_file} (instance {instance}) not found")
            continue
        meshes.append((classify(instance), Gmt(path)))
    return meshes


def symmetric_wheel_centers(meshes):
    """Wheel -> GMT-space wheel center, taken from the TIRE mesh's pivot (rims
    and brake calipers can carry unrelated authoring pivots)."""
    wheel_centers = {}
    for group, gmt in meshes:
        if group != "body" and group[0] == "wheel" and "TIRE" in gmt.name.upper():
            wheel_centers.setdefault(group[1], gmt.pivot)
    for group, gmt in meshes:
        if group != "body" and group[0] != "lamp":
            wheel_centers.setdefault(group[1], gmt.pivot)
    missing = [w for w in WHEELS if w not in wheel_centers]
    if missing:
        raise SystemExit(f"no wheel meshes for {missing}")
    # Mesh pivots carry sub-millimetre authoring noise between left and right;
    # the simulated car pulls to one side on an asymmetric layout, so each
    # axle is mirrored about the centerline.
    for left, right in (("fl", "fr"), ("rl", "rr")):
        half_track = 0.5 * (abs(wheel_centers[left][0]) + abs(wheel_centers[right][0]))
        y, z = 0.5 * (wheel_centers[left][1:] + wheel_centers[right][1:])
        for w in (left, right):
            wheel_centers[w] = np.array([np.sign(wheel_centers[w][0]) * half_track, y, z])
    return wheel_centers


def build_primitives(meshes, wheel_centers, z_mid, builder, lamp_materials, ground_align=None):
    """({group: {material name: Primitive}}, {wheel: tire positions}) in glTF space:
    body and lamps around the axle midpoint, wheel parts around their wheel center."""
    groups, tire_extent = {}, {}
    fz_gmt = wheel_centers["fl"][2]  # negative in GMT (+Z is rear)
    rz_gmt = wheel_centers["rl"][2]  # positive in GMT
    for group, gmt in meshes:
        car_space = group == "body" or group[0] == "lamp"  # positions relative to the axle midpoint
        if car_space:
            pos = (gmt.pos + (gmt.pivot - [0.0, 0.0, z_mid])) * GMT_TO_GLTF
            if ground_align is not None:
                go_y, frh, rrh = ground_align
                # Interpolate static ride height between front and rear axles (GMT Z -> glTF Z).
                zf = fz_gmt - z_mid
                zr = rz_gmt - z_mid
                t = np.clip((pos[:, 2] - zr) / (zf - zr), 0.0, 1.0)
                pos = pos.copy()
                pos[:, 1] += go_y + rrh + (frh - rrh) * t
        else:
            # Moveable wheel/spindle instances in rF2 are authored directly in
            # wheel-local coordinates; sub-mesh pivots (e.g. BMW rims) are not
            # relative offsets from the tire center.
            pos = gmt.pos * GMT_TO_GLTF
        route = None
        if group != "body" and group[0] == "lamp":
            names = gmt.material_block_names
            tail_bar = group[1] == TAIL_SOURCE_KIND and "BLGLO_992_TLIGHTS" in names
            shared = next((key for key in LAMP_SHARED_MATERIALS if key in names), None) \
                if group[1] == TAIL_SOURCE_KIND else None

            def shared_texture(name):
                return [LAMP_SHARED_MATERIALS[shared]] if shared and name in (shared, "A") else None

            def resolve(name, gmt_textures, kind=group[1]):
                if name == "?":
                    return None
                if shared_texture(name):
                    return lamp_materials.get("tail", shared_texture(name))
                if name == "":
                    return lamp_materials.get("tail", gmt_textures) if tail_bar else None
                return lamp_materials.get(kind, gmt_textures)

            def route(name, mat):
                if name != "" and not shared_texture(name):
                    if group[1] == TAIL_SOURCE_KIND:
                        tail_mat = lamp_materials.get("tail")
                        if tail_mat is not None and tail_mat is not mat:
                            return [(groups.setdefault(("lamp", "tail"), {}), tail_mat),
                                    (groups.setdefault(group, {}), mat)]
                    return [(groups.setdefault(group, {}), mat)]
                # The bar (or the Ferrari's ring) glows in the tail state and, brighter, under braking.
                out = [(groups.setdefault(("lamp", "tail"), {}), mat)]
                brake_mat = lamp_materials.get(group[1])
                if brake_mat is not None:
                    out.append((groups.setdefault(group, {}), brake_mat))
                return out
        else:
            def resolve(name, gmt_textures):
                if name in SKIP_MATERIALS or SKIP_MATERIAL_RE.search(name):
                    return None
                return builder.get(name, gmt_textures)
        add_mesh_primitives(groups.setdefault(group, {}), gmt, pos, resolve, route)
        if not car_space and "TIRE" in gmt.name.upper():
            tire_extent[group[1]] = pos
    return groups, tire_extent


def add_mesh_primitives(prims, gmt, pos, resolve, route=None):
    """Append the mesh's non-degenerate faces to one primitive per material;
    `resolve(material name, GMT textures)` is the glTF material or None to skip and
    `route(material name, material)` optionally returns [(primitive dict, material)] targets."""
    nrm = gmt.nrm * GMT_TO_GLTF
    tan = gmt.tangent * GMT_TO_GLTF
    btan = gmt.bitangent * GMT_TO_GLTF
    a, b, c = (pos[gmt.tris[:, k]] for k in range(3))
    has_area = np.linalg.norm(np.cross(b - a, c - a), axis=1) > 1e-12
    for mat_index in np.unique(gmt.face_mat):
        mat_name, gmt_textures = gmt.materials[mat_index]
        select = (gmt.face_mat == mat_index) & has_area
        mat = resolve(mat_name, gmt_textures) if select.any() else None
        if mat is None:
            continue
        for target, target_mat in (route(mat_name, mat) if route else [(prims, mat)]):
            prim = target.setdefault(target_mat.name, Primitive(target_mat))
            prim.add(pos, nrm, gmt.uv, gmt.uv_b, gmt.uv_c, tan, btan, gmt.tris[select])


def build_layout(groups, tire_extent, wheel_centers, z_mid, ground_align=None):
    """layout.json in engine space (glTF space with Z negated)."""
    to_engine = np.array([1.0, 1.0, -1.0])
    wheels = {}
    for w in WHEELS:
        tire = tire_extent[w]
        radius = float(np.hypot(tire[:, 1], tire[:, 2]).max())
        center = (wheel_centers[w] - [0.0, 0.0, z_mid]) * GMT_TO_GLTF * to_engine
        if ground_align is not None:
            # Ground plane sits at Y=0, so each wheel hub sits at its loaded radius.
            center[1] = radius
        wheels[w] = {"center": rounded(center),
                     "radius": round(radius, 5),
                     "width": round(float(np.ptp(tire[:, 0])), 5)}
    body_pts = np.concatenate([np.concatenate(p.pos) for p in groups["body"].values()]) * to_engine
    return {
        "wheels": wheels,
        "bodyBounds": {"min": rounded(body_pts.min(axis=0)), "max": rounded(body_pts.max(axis=0))},
        "hullPoints": [rounded(p) for p in hull_points(body_pts)],
    }


def print_lamps(groups, lights, z_mid):
    """Engine-space lamp group bounds and the vehicle.json light snippet."""
    to_engine = np.array([1.0, 1.0, -1.0])
    print("Lamp groups (engine space):")
    for group, prims in sorted(groups.items(), key=lambda kv: str(kv[0])):
        if group != "body" and group[0] == "lamp" and prims:
            pts = np.concatenate([np.concatenate(p.pos) for p in prims.values()]) * to_engine
            print(f"  lamps_{group[1]}: min {rounded(pts.min(axis=0), 3)} max {rounded(pts.max(axis=0), 3)}")
    print("Lights for vehicle.json (engine space: +X right, +Y up, +Z forward; LMU values as comments):")
    entries = []
    for name, props in lights:
        entry = {"name": name, "type": props["Type"]}
        pos = np.array(props["Pos"]) * GMT_TO_GLTF
        entry["position"] = rounded((pos - [0.0, 0.0, z_mid]) * to_engine, 4)
        if "Dir" in props:
            direction = np.array(props["Dir"]) * GMT_TO_GLTF * to_engine
            entry["direction"] = rounded(direction / np.linalg.norm(direction), 4)
        entries.append((name, props, entry))
    for i, (name, props, entry) in enumerate(entries):
        lmu = ", ".join(f"{key}={props[key]}" for key in ("Range", "Hotspots", "Intensity", "Color", "Falloff",
                                                         "Attenuate") if key in props)
        print(f"  // {name}: LMU {lmu}")
        print("  " + json.dumps(entry) + ("," if i + 1 < len(entries) else ""))


def print_summary(out_dir, veh_path, veh, builder, textures, out_files, layout):
    print(f"Output: {out_dir}")
    print(f"Livery: {builder.livery.name} ({veh_path.name}, {veh.get('description', '')})")
    for stem, (verts, tris, nprims) in out_files.items():
        print(f"  {stem}.gltf: {verts} verts, {tris} tris, {nprims} materials")
    for w in WHEELS:
        print(f"  wheel {w}: {layout['wheels'][w]}")
    print(f"  bodyBounds {layout['bodyBounds']}, {len(layout['hullPoints'])} hull points")
    print(f"  {len(textures.written)} textures")
    print("Materials:")
    for line in builder.report:
        print("  " + line)


if __name__ == "__main__":
    main()
