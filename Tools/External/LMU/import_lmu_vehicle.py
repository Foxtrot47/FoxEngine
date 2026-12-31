"""Import a Le Mans Ultimate car (rFactor 2 gMotor assets) as FoxEngine vehicle visuals.

Usage:
    python Tools/External/LMU/import_lmu_vehicle.py <raw_dir> <livery.veh> [--out DIR]
        [--view-distance M] [--max-texture-size N] [--textures DIR...]

<raw_dir> is the directory of files extracted from the car's .mas archives
(GMT meshes, .gen, .veh, material .json, DDS textures); --textures adds the
game's decrypted shared textures (Core/Vehicles/Cmaps.mas).

Outputs (default Projects/Showcase/Assets/Vehicles/Porsche911GT3R/):
    body.gltf/.bin                 chassis, bodywork, exterior lights
    cockpit.gltf/.bin              what the driver's camera sees (the .gen's COCKPIT instance)
    cockpit_outside.gltf/.bin      what every other camera sees instead: the simpler interior,
                                   helmet and tinted windows (absent: cockpit.gltf serves both)
    steering_wheel.gltf/.bin       turns with the steering
    driver.gltf/.bin, driver.rig   driver in the straight-ahead pose; skin and arm poses
    dash.json                      the live display's gauges (see lmu_cockpit.py)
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
             2 m cockpit-only meshes; COCKPIT and WHEEL use the nearest LODs),
             excluding Render=False shadow/SDF proxies.
             Instances are classified by name: <LF|RF|LR|RR>TIRE -> wheel,
             ...SPINDLE -> spindle, HLIGHT* -> head lamp, BLIGHT* -> brake lamp,
             the cockpit parts as listed above, everything else -> body.
             Motion-blur rims and exterior displays are skipped.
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
    frames (see LAMP_FRAMES). The Porsche's BLGLO_992_TLIGHTS (tail bar, part of
    BLGLO_DS) becomes the "tail" lamp group. The .gen's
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

import lmu_cockpit
from lmu_assets import (REPO_ROOT, Material, MaterialBuilder, Primitive, RawDir, Gmt, TextureSlot,
                        TextureWriter, linear_to_srgb, load_rgba, material_slug, rounded, strip_comment, write_gltf)

DEFAULT_OUT = REPO_ROOT / "Projects" / "Showcase" / "Assets" / "Vehicles" / "Porsche911GT3R"

WHEELS = ("fl", "fr", "rl", "rr")
WHEEL_PREFIX = {"LF": "fl", "RF": "fr", "LR": "rl", "RR": "rr"}
GMT_TO_GLTF = np.array([-1.0, 1.0, 1.0])  # X mirror; see "Frames" above

# Remaining opacity of the exterior glass tint (see VehicleMaterialBuilder._clear_glass).
GLASS_TINT_SCALE = 0.2

COCKPIT_DISTANCE = 0.5  # m, LOD distance of the parts around the driver
# Instances (or meshes) drawn only for cameras outside the cockpit.
OUTSIDE_INSTANCE = re.compile(r"COCKPIT.+|EXT_COCKPIT|C7R_BODYIN|HELMET|WIPER")
OUTSIDE_INTERIOR = re.compile(r"COCKPIT.+|EXT_COCKPIT|C7R_BODYIN")
OUTSIDE_MESH = re.compile(r"HANS", re.I)

# Instances whose meshes are not part of the static car.
SKIP_INSTANCES = {"DISPLAYPANEL_992"}
SKIP_MESH = re.compile(r"RIM_?BLUR", re.I)

# Lamp glow instances -> lamp group.
LAMP_INSTANCES = {"HLIGHTDS": "head", "HLIGHTPS": "head", "BLIGHTDS": "brake", "BLIGHTPS": "brake"}
# The tail bar's material in the Porsche's BLIGHT* meshes, which are otherwise the "brake" group.
TAIL_BAR_MATERIAL = "BLGLO_992_TLIGHTS"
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
# Glow material -> its texture, for BLIGHT* quads that serve both the tail and the brake lamp.
LAMP_SHARED_MATERIALS = {"F488GTE_LIGHTGLOW": "F488_LightGlow_ALBA_.DDS"}

# Materials not drawn: glows, exterior number panels, overlays on the mirrors the engine draws, and
# WCSWHEEL, the map sticker of the track the game is on.
SKIP_MATERIALS = {
    "?", "", "BLGLO_992_BRAKES", "HLGLO_992_Y", "DISCGLOW", "DISPLAYPANELBG_992", "992GT3-24_DECALS_EM",
    "WCSWHEEL", "F488GTE_LIGHTGLOW", "F488GTE_EXTLED",
}
SKIP_MATERIAL_RE = re.compile(
    r"(DISCGLOW|LIGHTGLOW|HLGLO|BLGLO|DISPLAYPANEL|MIRROR_?OVERLAY|MIRROR_DIRT|BACKFIRE|EXTLED|TRACKMAP)", re.I)
DISPLAY_SHADER = "L2DASHBOARD"  # self-lit screens and labels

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

TYRE = re.compile(r"TIRE|TYRE", re.I)

# Looks for other shared-texture materials by name, used when their albedo is not in the archives:
# (name pattern, linear base color, roughness, metallic).
FALLBACK_LOOKS = (
    (TYRE, (0.030, 0.030, 0.030), 0.88, 0.0),
    (re.compile(r"BRAKE_?SET", re.I), (0.20, 0.20, 0.21), 0.45, 0.8),
    (re.compile(r"RAIN_?LIGHT|PIT_?LIGHT|WARNING", re.I), (0.05, 0.01, 0.01), 0.30, 0.0),
    # Drawn live by the game (screens, flag and number panels): off.
    (re.compile(r"HUD|FLAG|DISPLAY|SWHEEL_?DATA|MIRROR_OVERLAY|GLIGHT", re.I), (0.01, 0.01, 0.01), 0.30, 0.0),
)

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
                # Two cars ship a stray character inside a number ("-0.¸2").
                props[key] = tuple(float(re.sub(r"[^\d.eE+-]", "", v)) for v in values.split(","))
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


def basename(path):
    """The file name of an LMU path, which mixes both separators."""
    return path.replace("\\", "/").rsplit("/", 1)[-1]


# --------------------------------------------------------------------------- materials

class VehicleMaterialBuilder(MaterialBuilder):
    """Adds the livery: WCCARBODY and the WC* driver, helmet, windshield and
    extra materials the .veh replaces."""

    def __init__(self, raw, textures, veh, cockpit_keys):
        super().__init__(raw, textures, dict(CONSTANT_MATERIALS))
        self.veh = veh
        self.readout = lmu_cockpit.readout_material(cockpit_keys)
        self.flag = cockpit_keys.get("flagdisplaybackground", "").upper()
        # The outside windscreen is only drawn for cameras outside when the cockpit has its own pane.
        self.has_inner_glass = False
        self.livery = raw.texture(veh["defaultlivery"])
        if self.livery is None:
            raise FileNotFoundError(f"livery {veh['defaultlivery']} not found")
        self.livery_stem = self.livery.stem
        self.extras = {k: v for k, v in veh.items() if re.fullmatch(r"extra\d+", k)}

    def get(self, name, gmt_textures):
        if name not in self.cache and not self._is_display(name):
            albedo = next((s for s in gmt_textures if not s.upper().startswith("_DEFTEX")), None)
            missing = albedo is None or self.raw.texture(albedo) is None
            # A stand-in gives way to the real texture (with --textures).
            if name in self.constants and not name.startswith("MIRROR") and not TYRE.search(name) \
                    and (not missing or self._override_texture(name) is not None):
                del self.constants[name]
            if TYRE.search(name) or (missing and self._override_texture(name) is None):
                for pattern, *look in FALLBACK_LOOKS:
                    if pattern.search(name):
                        self.constants[name] = tuple(look)
                        break
        return super().get(name, gmt_textures)

    def _override_texture(self, name):
        """Livery-specific replacement for a WC* material, following rFactor's naming."""
        suffix = {"WCDRIVER": "Driver", "WCHELMET": "Helmet", "WCWINDSHIELDOUT": "WindshieldOut",
                  "WCWINDSHIELDIN": "WindshieldIn"}.get(name)
        if suffix:
            named = self.veh.get(name.lower(), "").lstrip(":")  # WCDriver=":file.dds"
            return (self.raw.texture(named) if named else None) or self.raw.texture(self.livery_stem + suffix)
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
        if name == "WCWINDSHIELDOUT" and used and not self.has_inner_glass:
            self._clear_glass(mat, used)
        return used

    def _build_from_gmt(self, mat, name, gmt_textures):
        super()._build_from_gmt(mat, name, gmt_textures)
        if name.startswith(("WCWINDSHIELD", "WCWINDOW")):  # glass, also without a material JSON
            mat.alpha_mode = "BLEND"
            self._solid_mr(mat, 0.05, 0.0)
            source = self._override_texture(name) or \
                next((p for p in map(self.raw.texture, gmt_textures) if p is not None), None)
            if name == "WCWINDSHIELDOUT" and source is not None and not self.has_inner_glass:
                self._clear_glass(mat, source)

    def _clear_glass(self, mat, source):
        """The exterior glass texture holds a ~47% opaque dark tint (and an opaque
        frit frame): right for the outside view, but on a car without a separate
        interior pane this mesh is also seen from the cockpit. Keep the frame, thin
        the tint to a light one."""
        rgba = load_rgba(source)
        alpha = rgba[..., 3]
        rgba[..., 3] = np.where(alpha > 0.98, alpha, alpha * GLASS_TINT_SCALE)
        mat.base_color = TextureSlot(self.textures.encode(f"{mat.name}_alb.dds", rgba, "BC7_UNORM_SRGB"))

    def _is_display(self, name):
        return name.upper() in (self.readout, self.flag) or \
            (self.raw.json(name) or {}).get("shader") == DISPLAY_SHADER

    def _build_special(self, mat, name):
        if name == "WCCARBODY":
            self._build_livery(mat)
            return True
        if self._is_display(name):
            self._build_display(mat, name)
            return True
        return False

    def _build_display(self, mat, name):
        """A self-lit screen or label: black glass whose emissive texture is the picture. The engine
        shows the live gauges on READOUT_TEXTURE; the flag panel is off."""
        self._solid_mr(mat, 0.25, 0.0)
        definition = self.raw.json(name) or {}
        stem = next((t.get("Texture") for t in definition.get("textures") or [] if t.get("Name") == "sTex0"), None)
        # The game draws the gauges into the .tga background, which a car can show on several materials.
        live = definition.get("srcBlend") == "CUBEAB_SRCALPHA" and stem and name.upper() != self.flag \
            and self.raw.texture(stem) is None and self.raw.find(stem + ".tga") is not None
        if name.upper() == self.readout or live:
            mat.alpha_mode = "BLEND"
            mat.base_color = mat.emissive = lmu_cockpit.READOUT_TEXTURE
            self.textures.solid(Path(lmu_cockpit.READOUT_TEXTURE).name, [0, 0, 0, 0])
            self.report.append(f"{name}: live readout")
            return
        source = self.raw.texture(stem) if stem and name.upper() != self.flag else None
        if source is None:
            self._solid_color(mat, (0.005, 0.005, 0.005))
            self.report.append(f"{name}: screen, off")
            return
        rgba = load_rgba(source)
        base = np.zeros_like(rgba)
        base[..., 3] = 1.0
        if definition.get("srcBlend") == "CUBEAB_SRCALPHA":
            mat.alpha_mode = "BLEND"
            base[..., 3] = rgba[..., 3]
        rgba[..., 3] = 1.0
        mat.base_color = self.textures.encode(f"{mat.name}_alb.dds", base, "BC7_UNORM_SRGB")
        mat.emissive = self.textures.encode(f"dash_{material_slug(name)}.dds", rgba, "BC7_UNORM_SRGB")
        self.report.append(f"{name}: screen {source.name} {mat.alpha_mode}")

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
        # The game blends the glow in display space: its linear light is the mask's sRGB curve.
        glow = linear_to_srgb(linear_to_srgb(np.repeat(mask[..., None], 3, axis=-1)))
        emissive = np.concatenate([glow.astype(np.float32), one[..., None]], axis=-1)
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

class CockpitParts:
    """Which part of the car each .gen mesh belongs to (see "Outputs")."""

    def __init__(self, raw, gen, gen_string, view_distance):
        near = [(i, m) for i, m in read_gen(gen, gen_string, COCKPIT_DISTANCE) if i.upper() in ("COCKPIT", "WHEEL")]
        self.has_cockpit = any(i.upper() == "COCKPIT" for i, _ in near)
        far = read_gen(gen, gen_string, view_distance)
        if self.has_cockpit:
            far = [(i, m) for i, m in far if i.upper() not in ("COCKPIT", "WHEEL")]
        self.gmts = {}
        self.parts = []
        for instance, mesh_file in near + far:
            if instance in SKIP_INSTANCES or SKIP_MESH.search(mesh_file):
                continue
            path = raw.find(mesh_file)
            if path is None:
                print(f"warning: {mesh_file} (instance {instance}) not found")
                continue
            if path not in self.gmts:
                self.gmts[path] = Gmt(path)
            self.parts.append((instance.upper(), path))
        drawn = lambda path: {name.upper() for name, _ in self.gmts[path].materials}
        self.inner_glass = any(i == "COCKPIT" and "WCWINDSHIELDIN" in drawn(p) for i, p in self.parts)
        # Meshes of outside panes; one that holds more than glass stays with the body.
        self.outer_glass = {p for i, p in self.parts if i != "COCKPIT" and drawn(p) & {"WCWINDSHIELDOUT", "WCWINDOWSOUT"}
                            and all(re.search("WINDOW|WINDSHIELD|GLASS", name) for name in drawn(p))} \
            if self.inner_glass else set()
        self.has_outside = any(OUTSIDE_INTERIOR.fullmatch(i) for i, _ in self.parts)
        self.driver_path, self.skin = None, None
        for instance, path in self.parts:
            if instance == "DRIVER" and self.driver_path is None and not OUTSIDE_MESH.search(path.name):
                skin = lmu_cockpit.Skin(self.gmts[path], path)
                if skin.names:
                    self.driver_path, self.skin = path, skin

    def group(self, instance, path):
        if self.has_cockpit:
            if instance == "COCKPIT":
                return "cockpit"
            if instance == "WHEEL":
                return "steering_wheel"
            if path == self.driver_path:
                return "driver"
            if OUTSIDE_INSTANCE.fullmatch(instance) or OUTSIDE_MESH.search(path.name) or path in self.outer_glass:
                return "cockpit_outside"
        return classify(instance)

    def meshes(self):
        """[(group, Gmt)]"""
        return [(self.group(i, p), self.gmts[p]) for i, p in self.parts]


CAR_SPACE_GROUPS = ("body", "cockpit", "cockpit_outside", "driver")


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
    ap.add_argument("--textures", type=Path, action="append", default=[])
    args = ap.parse_args()
    _, cockpit = import_visuals(args.raw, args.veh, args.out, args.hdv, args.view_distance, args.max_texture_size,
                                args.textures)
    print("Cockpit entries for vehicle.json:")
    print(json.dumps(cockpit, indent=2))


def import_visuals(raw_dir, veh_name, out, hdv=None, view_distance=3.0, max_texture_size=2048, shared=(),
                   keep_layout=False):
    """Writes the car's meshes, textures, dash.json and layout.json (unless `keep_layout`) into `out`.
    Returns each lamp group's points in engine space and the vehicle.json entries of the cockpit."""
    raw = RawDir(raw_dir, shared)
    veh_path = raw.find(veh_name)
    if veh_path is None:
        raise SystemExit(f"{veh_name} not found in {raw_dir}")
    veh = read_veh(veh_path)
    gen = raw.find(basename(veh["graphics"]))
    parts = CockpitParts(raw, gen, veh.get("genstring", ""), view_distance)
    ground_align = read_hdv_ground_alignment(raw.find(hdv)) if hdv else None
    info = raw.find(basename(veh.get("cockpit", ""))) if parts.has_cockpit else None
    cockpit_keys = lmu_cockpit.read_keys(info) if info else {}

    out.mkdir(parents=True, exist_ok=True)
    textures = TextureWriter(out, max_texture_size)
    builder = VehicleMaterialBuilder(raw, textures, veh, cockpit_keys)
    builder.has_inner_glass = parts.inner_glass
    lamp_materials = LampMaterials(raw, textures)

    meshes = parts.meshes()
    wheel_centers = symmetric_wheel_centers(meshes)
    z_mid = 0.5 * (wheel_centers["fl"][2] + wheel_centers["rl"][2])
    groups, tire_extent = build_primitives(meshes, wheel_centers, z_mid, builder, lamp_materials, ground_align)
    if not parts.has_outside and "cockpit_outside" in groups:
        # The .gen has no outside interior: cockpit.gltf is drawn for every camera, this only adds to it.
        print("note: cockpit.gltf is also the interior seen from outside")

    out_files = {}
    for group, prims in sorted(groups.items(), key=lambda kv: str(kv[0])):
        if not prims:
            continue
        stem = group if isinstance(group, str) else f"lamps_{group[1]}" if group[0] == "lamp" \
            else f"{group[0]}_{group[1]}"
        verts, tris = write_gltf(out / f"{stem}.gltf", stem, list(prims.values()),
                                 "FoxEngine Tools/import_lmu_vehicle.py")
        out_files[stem] = (verts, tris, len(prims))

    if keep_layout:
        layout = json.loads((out / "layout.json").read_text(encoding="utf-8"))
    else:
        layout = build_layout(groups, tire_extent, wheel_centers, z_mid, ground_align)
        (out / "layout.json").write_text(json.dumps(layout, indent=2), encoding="ascii")
    place = ground_placement(wheel_centers, z_mid, ground_align)
    cockpit = build_cockpit(out, raw, gen, parts, groups, builder, textures, cockpit_keys,
                            lambda p: place(p) * GLTF_TO_ENGINE, raw.find(hdv) if hdv else None) if cockpit_keys else {}
    for stale in {p.name for p in textures.dir.glob("*.dds")} - textures.written:
        (textures.dir / stale).unlink()
    textures.cleanup()
    print_summary(out, veh_path, veh, builder, textures, out_files, layout)
    print_lamps(groups, read_lights(gen), z_mid)
    lamps = {group[1]: np.concatenate([np.concatenate(p.pos) for p in prims.values()]) * GLTF_TO_ENGINE
             for group, prims in groups.items() if group[0] == "lamp" and prims}
    return lamps, cockpit


GLTF_TO_ENGINE = np.array([1.0, 1.0, -1.0])


def ground_placement(wheel_centers, z_mid, ground_align):
    """Car-space GMT points -> glTF space: axle midpoint origin, on the ground at the static ride heights."""
    front, rear = (wheel_centers[w][2] - z_mid for w in ("fl", "rl"))  # GMT: +Z is rear

    def place(points):
        placed = (points - [0.0, 0.0, z_mid]) * GMT_TO_GLTF
        if ground_align is not None:
            offset, front_ride, rear_ride = ground_align
            toward_front = np.clip((placed[:, 2] - rear) / (front - rear), 0.0, 1.0)
            placed[:, 1] += offset + rear_ride + (front_ride - rear_ride) * toward_front
        return placed
    return place


def steering_lock(hdv_path):
    """Degrees the steering wheel turns from straight to full lock at the .hdv's default setting."""
    text = re.sub(r"//.*", "", hdv_path.read_text(encoding="latin-1")) if hdv_path else ""
    setting = re.search(r"^\s*SteerLockSetting\s*=\s*(\d+)", text, re.M)
    turns = re.findall(r"SteerLockSpecial\s*=\s*\(\s*(\d+)\s*,.*?TurnsLockToLock\s*=\s*([\d.]+)", text)
    turns = {int(i): float(t) for i, t in turns}
    return round(180.0 * turns.get(int(setting.group(1)) if setting else -1, 1.5), 1)


def build_cockpit(out, raw, gen, parts, groups, builder, textures, keys, place, hdv_path):
    """Writes dash.json and driver.rig. Returns the vehicle.json entries (see AGENTS.md, vehicles):
    camera, steering wheel, driver, cockpit parts, dash and mirrors."""
    fov, pitch, offset = lmu_cockpit.cockpit_camera(next(p for n, p in raw.files.items() if n.endswith(".cam")))
    eye = place(np.array([lmu_cockpit.numbers(keys["eyepoint"])]) + offset)[0]
    entries = {"camera": {"position": rounded(eye, 3), "fov": fov, "pitch": pitch}, "visual": {}}

    lock = steering_lock(hdv_path)
    wheel = next((parts.gmts[p] for i, p in parts.parts if i == "WHEEL"), None)
    if wheel is not None:
        axis = np.array(lmu_cockpit.numbers(keys.get("steeringwheelaxis", "(0, 0, 1)"))) * GMT_TO_GLTF * [1.0, -1.0, 1.0]
        entries["visual"]["steeringWheel"] = {
            "mesh": "steering_wheel.gltf", "position": rounded(place(wheel.pivot[None])[0], 4),
            "axis": rounded(axis / np.linalg.norm(axis), 4), "maxAngleDeg": lock}
    animation = None
    if parts.driver_path is not None:
        named = re.findall(r"AnimFile\s*=\s*(\S*STEER\S*\.ANM)", gen.read_text(encoding="latin-1"), re.I)
        animation = next((p for p in map(raw.find, named) if p is not None), None)
    if animation is not None:
        gmt = parts.gmts[parts.driver_path]
        prims = []
        ordered = sorted(groups["driver"].values(), key=lambda p: (p.material.alpha_mode != "OPAQUE", p.material.name))
        for prim in ordered:
            chosen = [i for i, (name, _) in enumerate(gmt.materials) if builder.cache.get(name) is prim.material]
            prims.append((gmt, solid_faces(gmt)[np.isin(gmt.face_mat, chosen)[solid_mask(gmt)]]))
        lmu_cockpit.write_driver_rig(out / "driver.rig", prims, parts.skin, lmu_cockpit.read_animation(animation),
                                     place, lock)
        entries["visual"]["driver"] = {"mesh": "driver.gltf", "rig": "driver.rig"}
    elif "driver" in groups:
        entries["visual"]["driver"] = {"mesh": "driver.gltf"}
    cockpit = {"mesh": "cockpit.gltf"}
    if groups.get("cockpit_outside"):
        cockpit["outside"] = "cockpit_outside.gltf"
    if not parts.has_outside:
        cockpit["always"] = True
    occlusion = lmu_cockpit.write_cabin_volume(out, raw, place, lambda path: Gmt(path, with_materials=False))
    if occlusion:
        cockpit["occlusion"] = occlusion
    entries["visual"]["cockpit"] = cockpit

    lmu_cockpit.write_dash(out, raw, keys, textures)
    entries["visual"]["dash"] = "dash.json"
    entries["mirrors"] = lmu_cockpit.build_mirrors([parts.gmts[p] for i, p in parts.parts if i == "COCKPIT"], place, eye)
    return entries


def solid_mask(gmt):
    """Faces with an area; the others are dropped from every output."""
    a, b, c = (gmt.pos[gmt.tris[:, k]] for k in range(3))
    return np.linalg.norm(np.cross(b - a, c - a), axis=1) > 1e-12


def solid_faces(gmt):
    return gmt.tris[solid_mask(gmt)]


def symmetric_wheel_centers(meshes):
    """Wheel -> GMT-space wheel center, taken from the TIRE mesh's pivot (rims
    and brake calipers can carry unrelated authoring pivots)."""
    wheel_centers = {}
    for group, gmt in meshes:
        if group[0] == "wheel" and "TIRE" in gmt.name.upper():
            wheel_centers.setdefault(group[1], gmt.pivot)
    for group, gmt in meshes:
        if group[0] in ("wheel", "spindle"):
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
    place = ground_placement(wheel_centers, z_mid, ground_align)
    steering_pivot = next((gmt.pivot for group, gmt in meshes if group == "steering_wheel"), None)
    for group, gmt in meshes:
        car_space = group in CAR_SPACE_GROUPS or group[0] == "lamp"  # positions relative to the axle midpoint
        if car_space:
            pos = place(gmt.pos + gmt.pivot)
        elif group == "steering_wheel":
            pos = (gmt.pos + (gmt.pivot - steering_pivot)) * GMT_TO_GLTF
        else:
            # Moveable wheel/spindle instances in rF2 are authored directly in
            # wheel-local coordinates; sub-mesh pivots (e.g. BMW rims) are not
            # relative offsets from the tire center.
            pos = gmt.pos * GMT_TO_GLTF
        route = None
        if group[0] == "lamp":
            brake_mesh = group[1] == TAIL_SOURCE_KIND

            def shared_texture(name):
                return [LAMP_SHARED_MATERIALS[name]] if brake_mesh and name in LAMP_SHARED_MATERIALS else None

            def resolve(name, gmt_textures, kind=group[1]):
                if name in ("?", ""):
                    return None
                if shared_texture(name):
                    return lamp_materials.get("tail", shared_texture(name))
                if name == TAIL_BAR_MATERIAL:
                    return lamp_materials.get("tail", gmt_textures) if brake_mesh else None
                return lamp_materials.get(kind, gmt_textures)

            def route(name, mat):
                if name != TAIL_BAR_MATERIAL and not shared_texture(name):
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
        if group[0] == "wheel" and "TIRE" in gmt.name.upper():
            tire_extent[group[1]] = pos
    return groups, tire_extent


def add_mesh_primitives(prims, gmt, pos, resolve, route=None):
    """Append the mesh's non-degenerate faces to one primitive per material;
    `resolve(material name, GMT textures)` is the glTF material or None to skip and
    `route(material name, material)` optionally returns [(primitive dict, material)] targets."""
    nrm = gmt.nrm * GMT_TO_GLTF
    tan = gmt.tangent * GMT_TO_GLTF
    btan = gmt.bitangent * GMT_TO_GLTF
    has_area = solid_mask(gmt)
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
    body_pts = np.concatenate([np.concatenate(p.pos) for g in ("body", "cockpit", "cockpit_outside")
                               for p in groups.get(g, {}).values()]) * to_engine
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
        if group[0] == "lamp" and prims:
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
