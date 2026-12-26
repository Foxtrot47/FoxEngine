"""Import a Le Mans Ultimate track (rFactor 2 gMotor .scn + GMT meshes) as a FoxEngine level.

Usage:
    python Tools/External/LMU/import_lmu_track.py <raw_dir> [--shared DIR]... [--out DIR]
        [--scene FILE] [--name NAME] [--cell-size M] [--max-texture-size N]

<raw_dir> is the directory of files extracted from the track's .mas archives
(.scn, .AIW, GMT meshes, material .json, DDS textures). --shared adds
directories searched after it: the game's shared Core/Locations/Commonmaps.mas
(parked vehicles, crowds, flags, tents, pit equipment), which lmu_mas.py cannot
decrypt, dumped from the running game by lmu-gamerip tools/dump_mas_entries.py.

Outputs (default Projects/Showcase/Assets/Tracks/RoadAtlanta/ and
Projects/Showcase/Assets/Scenes/roadatlanta.json; --out/--scene/--name select
another track, e.g. Sebring):
    <kind>_<x>_<z>.gltf/.bin   rendered geometry, binned by triangle centroid
                               into --cell-size grid cells so each file is
                               frustum culled on its own:
        surface   CollTarget instances (asphalt, kerbs, grass, gravel, pit
                  lane): static mesh collider, no shadow casting
        scenery   ShadowCaster instances (buildings, barriers, trees, props)
        ground    everything else (far terrain, verges, and the decal meshes:
                  road lines and details, skid marks)
    <kind>_wide.gltf/.bin      meshes over 4 cells wide (far terrain, horizon,
                               far tree lines), kept whole
    collision.gltf/.bin        the .scn's Render=False collision proxies (walls,
                               armco, tyre walls): collider only, never drawn
    surfaces.json              FoxSurfaces table from the track's .tdf terrain
                               feedback (grip, bumps, rolling resistance, sink,
                               track limits per surface), named by the level's
                               settings.physics.surfaces
    textures/*.dds             BC-compressed, full mip chains
    track.json                 FoxTrack corridor from the .AIW (see read_aiw_track)
    <scene>                    FoxLevel with one mesh entity per file, a
                               CarSpawn and a RaceControl on pole position and
                               a camera behind it

Pipeline:
    .scn  -> instances. Skipped: Render=False helpers other than collision
             proxies (shadow casters, rain/irradiance volumes) and the x*
             timing triggers (xFinish, xSector1, ...), which the game collides
             with but cars pass through; ShadowObject shadow-only proxies;
             AnimFile instances (marshals, birds, helicopter), which need
             skeletal animation. Moveable signs render but do not collide.
    .gmt  -> world-space geometry (LMU track instances carry no transforms),
             except Moveable instances (ground ad and speed-limit signs): their
             vertices are rotated in place but centred on the origin, and the
             game puts them at the GMT header pivot, so the pivot is added.
             Every other track mesh has a zero pivot. Crowd cards are expanded
             along their stored tangent from their UV_D corner offsets; the
             L2IBLVEGETATION trees and bushes stay at their base point and
             become cylindrical billboards instead (the UV_D offsets travel in
             the `_BILLBOARD` vertex stream, the material carries
             extras.fox.billboard), see expand_billboards.
    material .json -> glTF metallic-roughness (lmu_assets.MaterialBuilder),
             plus what track shaders need: the albedo stage's UV scale or
             WorldPlanar mapping is baked into TEXCOORD_0, other WorldPlanar
             stages keep their own world X/Z mapping (extras.fox.worldUV:
             asphalt normals and the L2IBLROAD overlay), which L2IBLROAD also
             emits as the detail albedo with its measured neutral, _ALBR albedo
             alpha becomes roughness when no metalRough map exists, cutout
             _ALBA/_DCA albedo alpha becomes MASK, and road albedos keep 4096
             texels. Materials without JSON use their GMT texture list
             (_ALB*, _MR, _NM). Night glows, puddles, runtime screens and the
             session-dependent groove (rubber) map are dropped.
    decals -> LMU's decals are meshes lying 1-1.5 cm above the asphalt (the
             .scn's TERRAIN DECALS group): L2IBLROADDECAL road lines and road
             details, DECAL* materials (painted logos) and _DCA-albedo skid
             marks. Their materials become BLEND
             with extras.fox.decal (order = the material's sortOffset), which
             the engine draws over the surface below after the opaque pass with
             a depth bias, so soft edges and faint rubber keep their alpha
             instead of a 0.5 cutout. Puddle decals are wet-weather only and
             stay dropped; the L2IBLROAD materials' own decalMap layer (asphalt
             patches, SdfBlend) is not reproduced.
    terrain (L2IBLTERRAIN grass) -> a <material>.foxmat sidecar next to the
             glTFs (four world-planar albedo/rough layers, layer normals, splat
             map, overlay) that the engine's terrain shader blends per pixel;
             the glTF material references it through extras.fox.material.
    palette tint (parked vehicles, trucks, pit equipment) -> the palette swatch
             each vertex's UV_B picks becomes COLOR_0 (linear RGB), the albedo
             alpha stays the mask, and the material gets the albedoAlphaMask
             vertex tint (PaletteTint). VERTEXCOLOR=AlbedoMultiply materials get
             a white COLOR_0 and the multiply tint (their true colours are not
             decoded).
    ambient-light hulls (IRRAD_VOL_*) -> settings.reflectionProbes: one box
             probe per hull at the world AABB of its GMT vertices, blend
             distance 5 m. IRRAD_GLOBAL and the IRRADIANCE_PROBE blocks that
             reference the hulls are not used.
    .AIW  -> pole position (GridIndex 0); heading along the starting grid,
             height from the drivable surface below it.
    .tdf  -> one surface per drivable [FEEDBACK] section, named after its first
             Materials prefix: Dry grip, [BumpAmp, BumpWavelen] (track variables
             resolved), Sink, Legal, Resistance mapped through a saturating curve
             (RESISTANCE_MAX * r / (r + RESISTANCE_HALF)) as rolling resistance
             per N of load, type from Sound (rumble = kerb unless
             legal). Surface (CollTarget) materials name the section whose
             Materials prefix matches their LMU name (longest prefix, case-
             insensitive) in extras.fox.surface.

Frames:
    GMT world: left-handed, Y up; FoxEngine's frame is the same, so .scn/.AIW
    coordinates are engine coordinates. glTF out: (x, y, -z), which Assimp's
    ConvertToLeftHanded undoes; the Z mirror also turns GMT's clockwise
    winding into glTF's counter-clockwise. UVs are used as stored (like cars).
"""

import argparse
import json
import math
import re
from collections import defaultdict
from pathlib import Path

import numpy as np

from lmu_assets import (REPO_ROOT, LmuMaterialDefinition, MaterialBuilder, Primitive, RawDir, Gmt,
                        TextureWriter, UV_SET_INDEX, adjust, load_rgba, material_slug, rounded,
                        srgb_to_linear, strip_comment, write_gltf)

PROJECT_ASSETS = REPO_ROOT / "Projects" / "Showcase" / "Assets"
DEFAULT_OUT = PROJECT_ASSETS / "Tracks" / "RoadAtlanta"
DEFAULT_SCENE = PROJECT_ASSETS / "Scenes" / "roadatlanta.json"
GMT_TO_GLTF = np.array([1.0, 1.0, -1.0])  # see "Frames" above
GENERATOR = "FoxEngine Tools/import_lmu_track.py"

# Timing/pit gates (xFinish, XSECTOR1, XPITIN, ...). LMU varies the case, so
# match the name loosely and trust the Response line, which is what makes the
# game pass cars through instead of colliding with them.
TRIGGER_INSTANCE = re.compile(r"^x", re.I)
TRIGGER_RESPONSE = re.compile(r"Response\s*=\s*.*\b(TIMING|PITSTOP)\b", re.I)

# Dropped materials: wet-weather decals and screens/glows driven at runtime.
SKIP_MATERIALS = {"", "PUDDLE_DECAL", "SCREENFRAMEBUFFER", "BLD_MICHELINTOWER_GLOW"}
SKIP_SHADERS = re.compile(r"LUM")  # L2HIGHLUMTRACKSIDE, L2LOWLUMEMISSIVE: night lights

COLLISION_MATERIAL = "COLLISION_PROXY"
CONSTANT_MATERIALS = {COLLISION_MATERIAL: ((0.5, 0.5, 0.5), 1.0, 0.0)}
# Base color of props whose albedo is missing (Commonmaps.mas not dumped, see
# --shared): LMU's own _DEFTEX light grey makes parked trucks and RVs glare white.
MISSING_ALBEDO = (0.18, 0.18, 0.19)

KIND_CAST_SHADOWS = {"surface": False, "scenery": True, "ground": False}


def decal_order(definition):
    """The LMU sortOffset of a decal material, or None for any other material.

    Decals are geometry lying on another surface (road lines and details, skid
    marks, painted logos): an L2IBL*DECAL shader, a DECAL* material (Daytona's
    DECALLEMANS, DECALROADA on L2IBLSTANDARD), or LMU's _DCA (decal with alpha)
    albedo."""
    shader = definition.get("shader", "")
    name = (definition.get("name") or "").upper()
    albedo = next((t.get("Texture") or "" for t in definition.get("textures") or []
                   if t.get("Name") == "albedoMap"), "")
    if "DECAL" in shader or name.startswith("DECAL") or albedo.upper().endswith("_DCA"):
        return int(definition.get("sortOffset") or 0)
    return None


# --------------------------------------------------------------------------- .scn

class Instance:
    def __init__(self, name):
        self.name = name
        self.lines = []

    def flag(self, key):
        return any(re.search(key + r"\s*=\s*True", line, re.I) for line in self.lines)

    @property
    def rendered(self):
        return not any(re.search(r"Render\s*=\s*False", line, re.I) for line in self.lines)

    def meshes(self):
        """[(mesh file, CollTarget, ShadowCaster, ShadowObject)] of the instance's MeshFile lines."""
        out = []
        for line in self.lines:
            m = re.search(r"MeshFile\s*=\s*(\S+\.gmt)", line, re.I)
            if m:
                out.append((m.group(1), bool(re.search(r"CollTarget\s*=\s*True", line, re.I)),
                            "shadowcaster" in line.lower(), "shadowobject" in line.lower()))
        return out


MAX_SHADOW_RANGE = re.compile(r"^MaxShadowRange\s*=\s*\(\s*([0-9.]+)\s*\)", re.I)


def read_scn(path):
    """(instances, level shadow distance) of the scene; the distance is None when
    the file's top-level MaxShadowRange line is missing."""
    instances, current, pending, shadow_range = [], None, None, None
    for raw in path.read_text(encoding="latin-1").splitlines():
        line = strip_comment(raw)
        m = re.match(r"Instance\s*=\s*(\S+)", line, re.I)
        if m:
            pending = m.group(1)
        elif line.startswith("{") and pending:
            current = Instance(pending)
            instances.append(current)
            pending = None
        elif line.startswith("}"):
            current = None
        elif current is not None and line:
            current.lines.append(line)
        elif line:
            m = MAX_SHADOW_RANGE.match(line)
            if m:
                shadow_range = float(m.group(1))
    return instances, shadow_range


def classify(instance, coll_target, shadow_caster, shadow_object):
    """'surface' | 'scenery' | 'ground' | 'collision', or None to skip."""
    if not instance.rendered:
        if not coll_target or TRIGGER_INSTANCE.match(instance.name):
            return None
        if any(TRIGGER_RESPONSE.search(line) for line in instance.lines):
            return None
        return "collision"
    if shadow_object or any(re.search(r"AnimFile\s*=", line, re.I) for line in instance.lines):
        return None
    if coll_target and not instance.flag("Moveable"):
        return "surface"
    return "scenery" if shadow_caster else "ground"


# --------------------------------------------------------------------------- .tdf

# LMU's Resistance has no documented unit; a saturating curve maps grass (3000)
# to ~0.077 and gravel (35000) to ~0.222, slowing a coasting car hard while still
# letting a moving car power through gravel without immediately beaching.
RESISTANCE_HALF = 7500.0
RESISTANCE_MAX = 0.27


class TerrainFeedback:
    """The track's .tdf: drivable [FEEDBACK] sections as FoxSurfaces entries and
    the LMU material-name prefixes that select them."""

    def __init__(self, path):
        trackvars, sections, current, block = {}, [], None, None
        for raw in path.read_text(encoding="latin-1").splitlines():
            line = strip_comment(raw)
            if line.startswith("["):
                block = line.upper()
                current = {} if block == "[FEEDBACK]" else None
                if current is not None:
                    sections.append(current)
                continue
            if not line:
                continue
            if block == "[TRACKVARS]":
                key, _, value = line.partition("=")
                trackvars[key.strip()] = value.strip()
            elif current is not None:
                if line.lower().startswith("materials="):
                    current["materials"] = [m.strip() for m in line.split("=", 1)[1].split(",") if m.strip()]
                elif line.lower().startswith("wear="):
                    for token in re.findall(r"(\w+)=(\([^)]*\)|\S+)", line):
                        current[token[0].lower()] = trackvars.get(token[1], token[1])
        self.surfaces, self.prefixes = {}, []
        for section in sections:
            if "materials" not in section or "dry" not in section:
                continue  # walls and loose effects: not driven on
            name = section["materials"][0].lower()
            legal = section.get("legal", "true").lower() == "true"
            sound = section.get("sound", "dry").lower()
            if sound.startswith("rumble"):
                kind = "kerb" if not legal else "road"
            elif sound == "grass":
                kind = "grass"
            elif sound == "gravel":
                kind = "dirt" if name.startswith("dirt") else "gravel"
            else:
                kind = "road" if legal else "runoff"
            surface = {"type": kind, "grip": float(section["dry"])}
            if sound in ("rumble", "rumbleflat"):  # the branch of the car's sound tree; others follow `type`
                surface["sounds"] = {"lmu": sound}
            resistance = float(section.get("resistance", 0.0))
            if resistance > 0.0:
                surface["rollingResistance"] = round(RESISTANCE_MAX * resistance / (resistance + RESISTANCE_HALF), 6)
            amplitude = float(section.get("bumpamp", 0.0))
            if amplitude > 0.0:
                surface["bump"] = [amplitude, float(section.get("bumpwavelen", 1.0))]
            sink = float(section.get("sink", 0.0))
            if sink > 0.0:
                surface["sink"] = sink
            if not legal:
                surface["legal"] = False
            self.surfaces[name] = surface
            self.prefixes += [(prefix.lower(), name) for prefix in section["materials"]]
        self.used = set()

    def surface(self, material_name):
        """Surface name of an LMU material (longest matching prefix), or None."""
        lowered = material_name.lower()
        matches = [(len(prefix), name) for prefix, name in self.prefixes if lowered.startswith(prefix)]
        if not matches:
            return None
        name = max(matches)[1]
        self.used.add(name)
        return name

    def write(self, path, source):
        table = {
            "format": "FoxSurfaces",
            "version": 1,
            "_notes": [f"Generated by {GENERATOR} from {source} (rFactor terrain feedback)."],
            "surfaces": {name: self.surfaces[name] for name in sorted(self.used)},
        }
        path.write_text(json.dumps(table, indent=2) + "\n", encoding="ascii", newline="\n")


# --------------------------------------------------------------------------- materials

def cutout_alpha(path):
    """True when an albedo's alpha is a cutout mask rather than roughness
    (_ALBR) or clearcoat data: some fully clear texels and few mid-range ones."""
    if path.stem.upper().endswith(("_ALBR", "_ALBC")):
        return False
    alpha = load_rgba(path)[..., 3]
    return float(alpha.min()) < 0.05 and float(((alpha > 0.1) & (alpha < 0.9)).mean()) < 0.45


class PaletteTint:
    """A material LMU colours per vertex from a palette: each vertex's UV_B picks
    a swatch, and the albedo's alpha masks where it multiplies in (parked cars,
    RVs, trucks, fuel rigs, awnings). Two shader forms carry it:
        L2IBLSTANDARDBLEND  albedoAltMap on ALBEDOALTUV=UV_B, BLENDMASK=AlbedoA_A,
                            ALBEDOFUNCTION Multiply or MultiplySquare
        L2IBLCLEARCOAT      detailMap on DETAILMAP=UV_B, DETAILALBEDO=Multiply,
                            DETAILMASKING=AlbedoAlpha
    Both become the engine's albedoAlphaMask vertex tint: the swatch travels in
    COLOR_0, the material keeps its one albedo whose alpha is the mask."""

    MODE = "albedoAlphaMask"

    def __init__(self, palette, albedo, square):
        self.palette = palette   # float RGBA image
        self.albedo = albedo     # path of the albedo whose alpha is the mask
        self.square = square

    @staticmethod
    def of(lmu, raw):
        flags, stages = lmu.uv_flags, lmu.stages
        albedo = raw.texture(stages["albedoMap"]) if stages.get("albedoMap") else None
        if albedo is None:
            return None
        if (stages.get("albedoAltMap") and flags.get("ALBEDOALTUV") == "UV_B"
                and flags.get("BLENDMASK", "").startswith("Albedo")
                and flags.get("ALBEDOFUNCTION") in ("Multiply", "MultiplySquare")):
            palette, square = stages["albedoAltMap"], flags["ALBEDOFUNCTION"] == "MultiplySquare"
        elif (stages.get("detailMap") and flags.get("DETAILMAP") == "UV_B"
                and flags.get("DETAILALBEDO") == "Multiply" and flags.get("DETAILMASKING") == "AlbedoAlpha"):
            palette, square = stages["detailMap"], False
        else:
            return None
        path = raw.texture(palette)
        return PaletteTint(load_rgba(path), albedo, square) if path else None

    def swatches(self, uv_b):
        """Per-vertex swatch (sRGB, uint8 RGB) at UV_B, nearest texel."""
        h, w = self.palette.shape[:2]
        x = (np.mod(uv_b[:, 0], 1.0) * w).astype(np.int64).clip(0, w - 1)
        y = (np.mod(uv_b[:, 1], 1.0) * h).astype(np.int64).clip(0, h - 1)
        return (self.palette[y, x, :3] * 255 + 0.5).astype(np.uint8)

    def colors(self, uv_b):
        """Per-vertex linear RGB of the swatch at UV_B for COLOR_0, squared for
        MultiplySquare (the shader form multiplies the square of the swatch)."""
        colour = srgb_to_linear(self.swatches(uv_b).astype(np.float64) / 255.0)
        return (colour * colour if self.square else colour).astype(np.float32)


class TrackMaterialBuilder(MaterialBuilder):
    # Asphalt albedos are 4096x1024 strips; the default cap halves them and
    # leaves the racing line soft.
    ROAD_SHADER = "L2IBLROAD"
    ROAD_ALBEDO_CAP = 4096

    def __init__(self, raw, textures):
        super().__init__(raw, textures, CONSTANT_MATERIALS, bake_albedo_mapping=True)
        self.tints = {}
        self.neutrals = {}

    def _albedo_cap(self, lmu):
        return self.ROAD_ALBEDO_CAP if lmu.shader == self.ROAD_SHADER else None

    def overlay_neutral(self, path):
        """Mean of the sRGB-decoded top-mip RGB (average of the channel means):
        the linear overlay value that leaves the base albedo unchanged. Cached
        by texture stem."""
        key = path.stem.lower()
        if key not in self.neutrals:
            rgb = srgb_to_linear(load_rgba(path)[..., :3])
            self.neutrals[key] = float(np.mean([rgb[..., channel].mean() for channel in range(3)]))
        return self.neutrals[key]

    def palette_tint(self, name):
        """The material's PaletteTint, or None."""
        if name not in self.tints:
            definition = self.raw.json(name)
            self.tints[name] = PaletteTint.of(LmuMaterialDefinition(definition, self.raw), self.raw) \
                if definition else None
        return self.tints[name]

    def albedo_multiply(self, name):
        """True when the material multiplies mesh vertex colour into its albedo
        (VERTEXCOLOR=AlbedoMultiply) and its true vertex colours are unknown, so
        the mesh carries white: the tint mode is emitted for the engine, the
        colour is neutral."""
        definition = self.raw.json(name)
        return bool(definition) and \
            (definition.get("preprocessorFlags") or {}).get("VERTEXCOLOR") == "AlbedoMultiply"

    def _mean_color(self, stem):
        if stem and self.raw.texture(stem):
            return super()._mean_color(stem)
        return MISSING_ALBEDO

    def skipped(self, name):
        if name in SKIP_MATERIALS:
            return True
        definition = self.raw.json(name)
        return bool(definition and SKIP_SHADERS.search(definition.get("shader", "")))

    def camera_facing(self, name):
        """True for materials whose billboards LMU turns toward the camera."""
        definition = self.raw.json(name)
        return bool(definition) and definition.get("shader", "").startswith("L2IBLVEGETATION")

    def _build_from_json(self, mat, name, definition):
        mat.decal_order = decal_order(definition)
        super()._build_from_json(mat, name, definition)
        if mat.decal_order is not None:
            self.report.append(f"{name}: mesh decal, order {mat.decal_order}")

    def _alpha_mode(self, lmu, albedo):
        if decal_order(lmu.definition) is not None:
            # Coverage blends over the surface below; a cutout would drop soft
            # edges and most of the skid marks (85% of their alpha is below 0.5).
            return "BLEND"
        mode = super()._alpha_mode(lmu, albedo)
        if mode == "OPAQUE" and albedo and not self._alpha_is_data(lmu) and cutout_alpha(albedo):
            return "MASK"
        return mode

    def _json_detail_albedo(self, mat, lmu, name):
        """A palette-tinted material carries its swatches in COLOR_0, so the map
        its detail stage names is that palette, not a detail layer: emitting it
        would tint twice and on the stage's own UV set, not UV_B. L2IBLROAD's
        world-planar overlay (`Track_Asphalt_ova`) is the road's grain and
        becomes the detail albedo; its world-planar normal map already comes
        through the normal slot."""
        if lmu.stages.get("detailMap") and self.palette_tint(name) is not None:
            self.report.append(f"{name}: dropped detail albedo (palette tint in COLOR_0)")
            return
        super()._json_detail_albedo(mat, lmu, name)
        if lmu.shader != self.ROAD_SHADER:
            return
        if lmu.groove_map():
            self.report.append(f"{name}: groove map not reproduced")
        if mat.detail_albedo:
            if lmu.slot("overlay"):
                self.report.append(f"{name}: dropped overlay (detail albedo in use)")
            return
        slot = lmu.slot("overlay")
        if slot is None:
            return
        self._copy_slot(mat, "detail_albedo", slot)
        mat.detail_albedo_mode = "overlay"
        mat.detail_albedo_strength = 1.0
        mat.detail_albedo_neutral = self.overlay_neutral(slot.path)

    def _json_metal_rough(self, mat, lmu):
        _, mr = lmu.texture("metal_rough")
        _, albedo = lmu.albedo()
        if mr is None and not lmu.is_glass and albedo and albedo.stem.upper().endswith("_ALBR"):
            self._roughness_from_alpha(mat, albedo, lmu.adjust_amount("Roughness"),
                                       lmu.adjust_amount("Metallic"))
            return albedo
        return super()._json_metal_rough(mat, lmu)

    def _roughness_from_alpha(self, mat, albedo, rough_adjust=0.5, metal_adjust=0.5):
        rough = adjust(load_rgba(albedo)[..., 3], rough_adjust)
        metal = np.full_like(rough, adjust(0.0, metal_adjust))
        packed = np.stack([np.ones_like(rough), rough, metal, np.ones_like(rough)], axis=-1)
        mat.metal_rough = self.textures.encode(f"{mat.name}_mr.dds", packed)

    def _build_from_gmt(self, mat, name, gmt_textures):
        """Slots of a GMT material block without JSON, picked by LMU suffix."""
        def first(pattern):
            for stem in gmt_textures:
                path = self.raw.texture(stem)
                if path and not path.stem.upper().startswith("_DEFTEX") and re.search(pattern, path.stem, re.I):
                    return path
            return None

        albedo, mr, normal = first(r"_ALB[A-Z]?$"), first(r"_MR$"), first(r"_NM$")
        if albedo:
            if cutout_alpha(albedo):
                mat.alpha_mode = "MASK"
            mat.base_color = self.textures.copy(albedo, self._mask_cutoff(mat))
        else:
            self._solid_color(mat, self._mean_color(None))
        if normal:
            mat.normal = self.textures.copy(normal)
        if mr:
            self._repack_mr(mat, mr, 0.5, 0.5)
        elif albedo and albedo.stem.upper().endswith("_ALBR"):
            self._roughness_from_alpha(mat, albedo)
        else:
            self._solid_mr(mat, 0.5, 0.0)
        self.report.append(f"{name}: no material JSON, base={albedo.name if albedo else 'const'} "
                           f"normal={'tex' if normal else '-'} mr={mr.name if mr else 'const'} "
                           f"{mat.alpha_mode}")


# --------------------------------------------------------------------------- terrain

class TerrainMaterials:
    """L2IBLTERRAIN materials -> glTF material + `<material>.foxmat` sidecar.

    LMU blends four world-planar tiled albedo layers (albedoRoughA..DMap) per
    pixel by the splatter map on UV_B, then tints the result by the splatter
    overlay on UV_B or the UV_C ribbon. The sidecar keeps that blend for the
    engine's terrain shader instead of baking one albedo per cell: layer UV =
    world (x, z) * UV_Scale.Albedo<layer>, u from world X and v from world Z
    (GMT world space is engine world space); the splat's R, G and B pick layers
    B, C and D over layer A. Layer normals are normalAMap on the first two
    layers and normalBMap on the last two (inferred from the shader forms, not
    decoded). The overlay's alpha weights a tint of the blended albedo. Roughness
    is the blended albedo alpha (LMU _ALBR); the pattern and mix maps are not
    reproduced. The glTF material keeps the standard slots as the engine's
    fallback when the sidecar cannot be used."""

    SHADER = "L2IBLTERRAIN"
    LAYERS = "ABCD"

    def __init__(self, raw, textures, builder):
        self.raw = raw
        self.textures = textures
        self.builder = builder
        self.materials = {}
        self.documents = {}  # sidecar file name -> JSON document
        self.report = []

    def is_terrain(self, name):
        definition = self.raw.json(name)
        return bool(definition) and definition.get("shader") == self.SHADER

    def get(self, name, gmt_textures):
        """The material of an L2IBLTERRAIN name, carrying its sidecar reference."""
        if name not in self.materials:
            self.materials[name] = self._build(name, gmt_textures)
        return self.materials[name]

    def write(self, out_dir):
        """Writes every referenced sidecar next to the glTFs."""
        for file_name, document in sorted(self.documents.items()):
            (out_dir / file_name).write_text(json.dumps(document, indent=2) + "\n", encoding="ascii",
                                              newline="\n")

    def _build(self, name, gmt_textures):
        mat = self.builder.get(name, gmt_textures)
        lmu = LmuMaterialDefinition(self.raw.json(name), self.raw, self.report)
        layers = self._layers(name, lmu)
        splat = self._texture(lmu, "splatterMap")
        if not layers or splat is None:
            self.report.append(f"{name}: standard material "
                               f"(no {'albedo layer' if not layers else 'splatter map'})")
            return mat
        file_name = f"{material_slug(name)}.foxmat"
        document = {"format": "FoxMaterial", "version": 1, "type": "terrain", "layers": layers,
                    "albedoAlphaIsRoughness": True,
                    "splat": {"texture": splat, "uvSet": 1,
                              "uvScale": rounded(lmu.uv_scale.get("Splatter", [1.0, 1.0]), 6)}}
        overlay = self._overlay(lmu)
        if overlay:
            document["overlay"] = overlay
        document["roughnessScale"] = 1.0
        self.documents[file_name] = document
        mat.foxmat = file_name
        self.report.append(f"{name}: {file_name}, {len(layers)} layers"
                           + (f", overlay uvSet {overlay['uvSet']} x{overlay['strength']:.2f}"
                              if overlay else ", no overlay"))
        return mat

    def _texture(self, lmu, stage):
        """Copied texture path (relative to the sidecar) of a material stage, or
        None when the stage is missing or its file is not in the archives."""
        stem = lmu.stages.get(stage)
        path = self.raw.texture(stem) if stem else None
        return self.textures.copy(path) if path else None

    def _layers(self, name, lmu):
        """The sidecar's layers: contiguous albedo layers from A, each with its
        world scale and (when present) its normal map."""
        layers = []
        for index, letter in enumerate(self.LAYERS):
            albedo = self._texture(lmu, f"albedoRough{letter}Map")
            if albedo is None:
                break
            layer = {"albedo": albedo}
            normal = self._texture(lmu, "normalAMap" if index < 2 else "normalBMap")
            if normal is not None:
                layer["normal"] = normal
            scale = lmu.uv_scale.get(f"Albedo{letter}", [1.0, 1.0])
            if abs(float(scale[0]) - float(scale[1])) > 1e-6:
                self.report.append(f"{name}: layer {letter} world scale {list(scale)} is not "
                                   f"uniform, using {scale[0]}")
            layer["worldScale"] = round(float(scale[0]), 6)
            layers.append(layer)
        return layers

    def _overlay(self, lmu):
        """The sidecar's overlay, or None. LMU turns the stage off with
        SPLATTEROVERLAYMAP=@Undef, and then the stage is absent too."""
        if lmu.uv_flags.get("SPLATTEROVERLAYMAP") in (None, "@Undef"):
            return None
        texture = self._texture(lmu, "splatterOverlayMap")
        uv_set = UV_SET_INDEX.get(lmu.uv_flags.get("SPLATTEROVERLAYUV"))
        if texture is None or uv_set not in (1, 2):
            return None
        terrain = ((lmu.definition.get("parameters") or {}).get("cbParameters") or {}).get("Terrain") or {}
        return {"texture": texture, "uvSet": uv_set,
                "uvScale": rounded(lmu.uv_scale.get("SplatterOverlay", [1.0, 1.0]), 6),
                "strength": round(float(terrain.get("SplatterOverlay", 1.0)), 6)}


# --------------------------------------------------------------------------- geometry

UP = np.array([0.0, 1.0, 0.0])


def expand_billboards(gmt, builder):
    """Expand an LMU mesh's fixed billboard quads in place; returns the
    (camera-facing, fixed) sprite counts.

    LMU stores all four corners of a billboard at its base point, with each
    corner's offset (side, up) in metres in UV_D, and its shader spreads them:
    along the stored tangent for crowd cards, which keep their authored facing,
    and toward the camera around the vertical axis for L2IBLVEGETATION trees and
    bushes, whose tangents are all +X. Crowd cards are expanded here; the
    camera-facing ones keep their base position, their UV_D offsets travel in the
    `_BILLBOARD` vertex stream, and their faces are marked in `billboard_faces`
    so the zero-area filter keeps them."""
    tri = gmt.tris
    a, b, c = (gmt.pos[tri[:, k]] for k in range(3))
    flat = np.linalg.norm(np.cross(b - a, c - a), axis=1) <= 1e-12
    offsets = gmt.uv_d[tri]
    quads = flat & (np.ptp(offsets, axis=1).max(axis=1) > 1e-6)
    camera = np.zeros(len(tri), dtype=bool)
    fixed = np.zeros(len(tri), dtype=bool)
    if quads.any():
        sprites = np.array([builder.camera_facing(name) for name, _ in gmt.materials], dtype=bool)
        sprite_faces = np.isin(gmt.face_mat, np.flatnonzero(sprites))
        camera = quads & sprite_faces
        fixed = quads & ~sprite_faces
        expand = np.unique(tri[fixed])
        gmt.pos[expand] += gmt.tangent[expand] * gmt.uv_d[expand, :1] + UP * gmt.uv_d[expand, 1:]
    gmt.billboard_faces = camera
    return int(camera.sum()) // 2, int(fixed.sum()) // 2


class CellGrid:
    """Output files: {stem: (kind, {material name: Primitive})} in glTF space.

    Triangles go to the grid cell of their centroid (<kind>_<x>_<z>). Meshes
    wider than WIDE_CELLS cells (far terrain, horizon) stay whole in
    <kind>_wide: binning them would scatter a few huge triangles over hundreds
    of cells. Collision proxies form one file."""

    WIDE_CELLS = 4

    def __init__(self, cell_size):
        self.cell_size = cell_size
        self.files = {}

    def add(self, kind, gmt, builder, terrain, feedback):
        a, b, c = (gmt.pos[gmt.tris[:, k]] for k in range(3))
        has_area = np.linalg.norm(np.cross(b - a, c - a), axis=1) > 1e-12
        billboard = getattr(gmt, "billboard_faces", None)
        if billboard is None:
            billboard = np.zeros(len(gmt.tris), dtype=bool)
        centroid = (a + b + c) / 3.0
        cells = np.floor(centroid[:, [0, 2]] / self.cell_size).astype(np.int64)
        whole = None
        if kind == "collision":
            whole = "collision"
        elif np.ptp(gmt.pos[:, [0, 2]], axis=0).max() > self.WIDE_CELLS * self.cell_size:
            whole = f"{kind}_wide"
        pos = gmt.pos * GMT_TO_GLTF
        nrm = gmt.nrm * GMT_TO_GLTF
        tan = gmt.tangent * GMT_TO_GLTF
        btan = gmt.bitangent * GMT_TO_GLTF
        added = 0
        for mat_index in np.unique(gmt.face_mat):
            mat_name, gmt_textures = gmt.materials[mat_index]
            if kind == "collision":
                mat_name, gmt_textures = COLLISION_MATERIAL, []
            elif builder.skipped(mat_name):
                continue
            select = (gmt.face_mat == mat_index) & (has_area | billboard)
            if not select.any():
                continue
            offsets = None
            if billboard[select].any():
                # One material is one kind; a camera-facing sprite's faces stay at
                # the base point and carry their UV_D corner offsets instead.
                if not billboard[select].all():
                    raise ValueError(f"{mat_name}: billboard and non-billboard faces share a material")
                offsets = gmt.uv_d
            color = None
            if terrain.is_terrain(mat_name):
                mat = terrain.get(mat_name, gmt_textures)
                uv = gmt.uv
            else:
                mat = builder.get(mat_name, gmt_textures)
                uv = gmt.pos[:, [0, 2]] if mat.uv_source == "WorldPlanar" else gmt.uv
                tint = builder.palette_tint(mat_name)
                if tint is not None:
                    # Per-vertex palette swatch in COLOR_0; the albedo's alpha is
                    # the mask the engine tints through.
                    mat.vertex_tint = tint.MODE
                    color = tint.colors(gmt.uv_b)
                elif builder.albedo_multiply(mat_name):
                    # VERTEXCOLOR=AlbedoMultiply: true vertex colours unknown, so
                    # the stream is white (neutral) and the mode still emitted.
                    mat.vertex_tint = "multiply"
                    color = np.ones((len(gmt.pos), 3), np.float32)
            if offsets is not None:
                builder.mark_billboard(mat)
            if kind == "surface":
                mat.surface = feedback.surface(mat_name)
            if whole:
                parts = [(whole, select)]
            else:
                parts = [(f"{kind}_{cx}_{cz}", select & (cells[:, 0] == cx) & (cells[:, 1] == cz))
                         for cx, cz in np.unique(cells[select], axis=0)]
            for stem, faces in parts:
                prims = self.files.setdefault(stem, (kind, {}))[1]
                prims.setdefault(mat.name, Primitive(mat)).add(
                    pos, nrm, uv, gmt.uv_b, gmt.uv_c, tan, btan, gmt.tris[faces], color, offsets)
            added += int(select.sum())
        return added


def surface_height(surfaces, x, z):
    """Highest drivable-surface Y under (x, z), or None (GMT space)."""
    best = None
    for gmt in surfaces:
        a, b, c = (gmt.pos[gmt.tris[:, k]] for k in range(3))
        # Barycentric coordinates of (x, z) in each triangle's XZ projection.
        v0, v1 = (b - a)[:, [0, 2]], (c - a)[:, [0, 2]]
        v2 = np.array([x, z]) - a[:, [0, 2]]
        den = v0[:, 0] * v1[:, 1] - v1[:, 0] * v0[:, 1]
        with np.errstate(divide="ignore", invalid="ignore"):
            u = (v2[:, 0] * v1[:, 1] - v1[:, 0] * v2[:, 1]) / den
            v = (v0[:, 0] * v2[:, 1] - v2[:, 0] * v0[:, 1]) / den
            inside = (np.abs(den) > 1e-12) & (u >= 0) & (v >= 0) & (u + v <= 1)
        if inside.any():
            y = (a[:, 1] + u * (b - a)[:, 1] + v * (c - a)[:, 1])[inside].max()
            best = y if best is None else max(best, y)
    return best


# --------------------------------------------------------------------------- .AIW

def read_pole(aiw_path, rows=10):
    """(pole position, unit XZ race direction) from the AIW [GRID]: the
    direction is the grid's long axis, oriented toward pole. (Waypoints are no
    help here: near the grid the AIW interleaves grid-slot entries with them.)"""
    text = aiw_path.read_text(encoding="latin-1")
    grid = text.split("[GRID]", 1)[1].split("[", 1)[0]
    slots = np.array([[float(v) for v in s.split(",")] for s in re.findall(r"Pos=\(([^)]*)\)", grid)])
    xz = slots[:rows, [0, 2]]
    axis = np.linalg.svd(xz - xz.mean(axis=0))[2][0]
    if np.dot(xz[0] - xz.mean(axis=0), axis) < 0:
        axis = -axis
    return slots[0].copy(), axis


AIW_PATH_NAMES = ["fastest", "left", "right", "fast", "block"]  # wp_pathinfo2 path ids, [Features] definepath order


def read_aiw_track(aiw_path, name):
    """FoxTrack corridor from the AIW waypoints: the main loop (branch 0) in
    driving order from the start/finish line (lap distance 0), each waypoint's
    position, right (wp_perp), up (wp_normal) and widths (wp_width road and far
    widths, wp_dwidth collision widths) as the engine's hints, the pit lane
    (branch 1, from where the main loop branches into it until it rejoins) and
    the AI paths (wp_pathinfo2: lateral offset along wp_perp, speed in m/s)."""
    text = aiw_path.read_text(encoding="latin-1")
    body = text.split("[Waypoint]", 1)[1]

    def floats(block, key):
        m = re.search(key + r"=\(([^)]*)\)", block)
        return [float(v) for v in m.group(1).split(",")] if m else None

    waypoints = []
    for block in body.split("wp_pos=")[1:]:
        block = "wp_pos=" + block
        paths = {}
        for m in re.finditer(r"wp_pathinfo2=\(([^)]*)\)", block):
            values = [float(v) for v in m.group(1).split(",")]
            paths[int(values[0])] = (values[1], values[3])
        waypoints.append({
            "pos": floats(block, "wp_pos"), "perp": floats(block, "wp_perp"), "normal": floats(block, "wp_normal"),
            "width": floats(block, "wp_width"), "dwidth": floats(block, "wp_dwidth"),
            "score": floats(block, "wp_score")[1], "branch": int(floats(block, "wp_branchID")[0]),
            "ptrs": [int(v) for v in floats(block, "WP_PTRS")], "paths": paths})

    def chain(first, branch):
        order, i = [], first
        while i >= 0 and waypoints[i]["branch"] == branch and i not in order:
            order.append(i)
            i = waypoints[i]["ptrs"][1]
        return order

    main_ids = [i for i, w in enumerate(waypoints) if w["branch"] == 0]
    start = min(main_ids, key=lambda i: waypoints[i]["score"])
    main = chain(start, 0)
    if len(main) != len(main_ids):
        raise SystemExit(f"{aiw_path.name}: the main loop's next pointers visit {len(main)} of {len(main_ids)} waypoints")

    def path(ids):
        pos = np.array([waypoints[i]["pos"] for i in ids])
        perp = np.array([waypoints[i]["perp"] for i in ids])
        normal = np.array([waypoints[i]["normal"] for i in ids])
        widths = [[*waypoints[i]["width"][:4], *waypoints[i]["dwidth"][:2]] for i in ids]
        return pos, perp, normal, widths

    pos, perp, normal, widths = path(main)
    # wp_perp is the engine's right (up x forward in this left-handed frame).
    forward = np.roll(pos, -1, axis=0) - np.roll(pos, 1, axis=0)
    right = np.cross(normal, forward)
    sign = 1.0 if np.sum(np.einsum("ij,ij->i", right, perp)) > 0 else -1.0
    out = {
        "format": "FoxTrack",
        "version": 1,
        "name": name,
        "_notes": [f"Generated by Tools/External/LMU/import_lmu_track.py from {aiw_path.name}: main loop from the "
                   "start/finish line, widths [roadL, roadR, farL, farR, collisionL, collisionR] from wp_width and "
                   "wp_dwidth (hints; the engine probes the edges), lines from wp_pathinfo2."],
        "main": {"points": rows(pos, 4), "right": rows(perp * sign, 4), "up": rows(normal, 4),
                 "widths": rows(widths, 3)},
    }

    lines = {}
    for path_id, line_name in enumerate(AIW_PATH_NAMES):
        if all(path_id in waypoints[i]["paths"] for i in main):
            lines[line_name] = {"lateral": [round(waypoints[i]["paths"][path_id][0] * sign, 3) for i in main],
                                "speed": [round(waypoints[i]["paths"][path_id][1], 3) for i in main]}
    if lines:
        out["lines"] = lines

    # Pit lane: the main waypoint whose branch pointer enters branch 1.
    entry = next((i for i in main if waypoints[i]["ptrs"][2] >= 0 and waypoints[waypoints[i]["ptrs"][2]]["branch"] == 1
                  and waypoints[waypoints[i]["ptrs"][2]]["ptrs"][0] == i), None)
    pit = chain(waypoints[entry]["ptrs"][2], 1) if entry is not None else []
    if len(pit) >= 2:
        pos, perp, normal, widths = path(pit)
        out["pitLane"] = {"points": rows(pos, 4), "right": rows(perp * sign, 4), "up": rows(normal, 4),
                          "widths": rows(widths, 3)}
    return out, len(main), len(pit), sorted(lines)


def rows(array, digits):
    return [rounded(row, digits) for row in array]


def write_track(path, track):
    path.write_text(json.dumps(track, separators=(",", ":"), allow_nan=False) + "\n", encoding="ascii", newline="\n")


# --------------------------------------------------------------------------- probes

IRRAD_VOLUME = re.compile(r"^IRRAD_VOL_", re.I)


def read_probes(instances, raw):
    """reflectionProbes settings of the scene's IRRAD_VOL_* ambient-light hulls:
    one box probe per hull, at the world AABB of the hull's GMT vertices
    (the hull meshes carry no transform and a zero pivot)."""
    probes = []
    for instance in instances:
        if not IRRAD_VOLUME.match(instance.name):
            continue
        for mesh_file, _coll, _caster, _shadow in instance.meshes():
            path = raw.find(mesh_file)
            if path is None:
                print(f"warning: {mesh_file} (instance {instance.name}) not found")
                continue
            gmt = Gmt(path, with_materials=False)
            pos = gmt.pos + gmt.pivot
            lo, hi = pos.min(axis=0), pos.max(axis=0)
            probes.append({
                "position": rounded((lo + hi) * 0.5, 3),
                "extents": rounded((hi - lo) * 0.5, 3),
                "blendDistance": 5.0,
            })
    if len(probes) > 8:
        print(f"warning: {len(probes)} IRRAD_VOL hulls, keeping the first 8 (engine limit)")
        del probes[8:]
    return probes


# --------------------------------------------------------------------------- scene

def write_scene(path, name, mesh_entries, pole, yaw, bounds_min, bounds_max, floor_top, surfaces, track,
                probes=None):
    forward = np.array([math.sin(math.radians(yaw)), 0.0, math.cos(math.radians(yaw))])
    eye = pole - forward * 8.0 + [0.0, 2.5, 0.0]
    entities = [
        {"id": "", "name": "Main Camera", "components": {"camera": {
            "eye": rounded(eye, 3), "yaw": round(yaw, 3), "pitch": -8, "nearZ": 0.05, "farZ": 4000}}},
        {"id": "", "name": "Sun", "components": {"directionalLight": {
            "elevation": 42.0, "azimuth": -35.0, "intensity": 2.6, "color": [1.0, 0.93, 0.82]}}},
        {"id": "", "name": "Car Spawn", "actor": "Assets/Scripts/Actors/CarSpawn.lua", "components": {
            "transform": {"position": rounded(pole, 3), "rotationDegrees": [0, round(yaw, 3), 0]}}},
        {"id": "", "name": "Race Control", "actor": "Assets/Scripts/Actors/RaceControl.lua", "components": {
            "transform": {"position": rounded(pole, 3), "rotationDegrees": [0, round(yaw, 3), 0]}}},
    ]
    for mesh_path, kind in mesh_entries:
        entities.append({"id": "", "name": Path(mesh_path).stem, "components": {"meshRenderer": {
            "mesh": mesh_path,
            "castShadows": KIND_CAST_SHADOWS.get(kind, False),
            "receiveShadows": True,
            "collision": kind in ("surface", "collision"),
            "visible": kind != "collision"}}})
    for i, entity in enumerate(entities, start=1):
        entity["id"] = f"{i:016X}"
    margin = 100.0
    level = {
        "format": "FoxLevel",
        "version": 2,
        "name": name,
        "settings": {
            "environment": {"iblIntensity": 1.0, "diffuseIBLSaturation": 0.0, "skyMode": "procedural"},
            "physics": {
                # Safety net below the whole track; the surfaces carry the cars.
                "floor": {"min": rounded([bounds_min[0] - margin, floor_top - 1.0, bounds_min[2] - margin], 3),
                          "max": rounded([bounds_max[0] + margin, floor_top, bounds_max[2] + margin], 3),
                          "friction": 0.9, "restitution": 0.05},
                "surfaces": surfaces,
                "characterSpawn": rounded(pole + [0.0, 1.0, 0.0], 3),
                "gravity": True,
            },
            "ai": {"track": track},
        },
        "entities": entities,
    }
    if probes:
        level["settings"]["reflectionProbes"] = probes
    path.write_text(json.dumps(level, indent=2, allow_nan=False) + "\n", encoding="ascii",
                    newline="\n")


# --------------------------------------------------------------------------- main

def project_path(path):
    """Project-relative "Assets/..." path of a file under the Showcase project."""
    return path.resolve().relative_to(PROJECT_ASSETS.parent).as_posix()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("raw", type=Path, help="directory of files extracted from the track's .mas archives")
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--scene", type=Path, default=DEFAULT_SCENE)
    ap.add_argument("--name", default="Road Atlanta")
    ap.add_argument("--cell-size", type=float, default=250.0)
    ap.add_argument("--max-texture-size", type=int, default=2048)
    ap.add_argument("--shared", type=Path, action="append", default=[],
                    help="extra directory searched for materials and textures (repeatable)")
    ap.add_argument("--track-only", action="store_true",
                    help="only rewrite track.json from the AIW and point the existing scene's settings.ai.track at it")
    args = ap.parse_args()

    raw = RawDir(args.raw, args.shared)
    aiw = next((p for p in raw.files.values() if p.suffix.lower() == ".aiw"), None)
    if aiw is None:
        raise SystemExit(f"{args.raw} needs an .AIW")
    args.out.mkdir(parents=True, exist_ok=True)
    track, main_count, pit_count, line_names = read_aiw_track(aiw, args.name)
    write_track(args.out / "track.json", track)
    track_path = project_path(args.out / "track.json")
    print(f"Track: {main_count} main and {pit_count} pit lane waypoints, lines {', '.join(line_names) or 'none'}")
    if args.track_only:
        level = json.loads(args.scene.read_text(encoding="utf-8"))
        level["settings"].setdefault("ai", {})["track"] = track_path
        args.scene.write_text(json.dumps(level, indent=2, allow_nan=False) + "\n", encoding="ascii", newline="\n")
        print(f"Output: {args.out / 'track.json'}  scene: {args.scene}")
        return
    scn = next((p for p in raw.files.values() if p.suffix.lower() == ".scn"), None)
    tdf = next((p for p in raw.files.values() if p.suffix.lower() == ".tdf"), None)
    if scn is None or tdf is None:
        raise SystemExit(f"{args.raw} needs a .scn and a .tdf")
    feedback = TerrainFeedback(tdf)

    for stale in [*args.out.glob("*.gltf"), *args.out.glob("*.bin"), *args.out.glob("*.foxmat"),
                  *args.out.glob("textures/*.dds")]:
        stale.unlink()
    textures = TextureWriter(args.out, args.max_texture_size)
    builder = TrackMaterialBuilder(raw, textures)
    grid = CellGrid(args.cell_size)
    terrain = TerrainMaterials(raw, textures, builder)

    gmts, surfaces, counts = {}, [], defaultdict(int)
    camera_facing, fixed = 0, 0
    instances, shadow_distance = read_scn(scn)
    probes = read_probes(instances, raw)
    for instance in instances:
        for mesh_file, coll_target, caster, shadow_object in instance.meshes():
            kind = classify(instance, coll_target, caster, shadow_object)
            if kind is None:
                counts["skipped"] += 1
                continue
            key = mesh_file.lower()
            if key not in gmts:
                path = raw.find(mesh_file)
                if path is None:
                    print(f"warning: {mesh_file} (instance {instance.name}) not found")
                    continue
                gmt = Gmt(path, with_materials=kind != "collision")
                gmt.pos = gmt.pos + gmt.pivot
                if kind != "collision":
                    facing, cards = expand_billboards(gmt, builder)
                    camera_facing += facing
                    fixed += cards
                gmts[key] = gmt
            counts[kind] += grid.add(kind, gmts[key], builder, terrain, feedback)
            if kind == "surface":
                surfaces.append(gmts[key])

    terrain.write(args.out)
    feedback.write(args.out / "surfaces.json", tdf.name)
    mesh_entries = []
    for stem, (kind, prims) in sorted(grid.files.items()):
        write_gltf(args.out / f"{stem}.gltf", stem, list(prims.values()), GENERATOR)
        mesh_entries.append((project_path(args.out / f"{stem}.gltf"), kind))
    textures.cleanup()

    pole, direction = read_pole(aiw)
    ground = surface_height(surfaces, pole[0], pole[2])
    if ground is not None:
        pole[1] = ground
    yaw = math.degrees(math.atan2(direction[0], direction[1]))
    positions = np.concatenate([g.pos for g in surfaces])
    everything = np.concatenate([g.pos for g in gmts.values()])
    write_scene(args.scene, args.name, mesh_entries, pole, yaw, everything.min(axis=0),
                everything.max(axis=0), float(positions[:, 1].min()) - 40.0,
                project_path(args.out / "surfaces.json"), track_path, probes)
    print(f"Output: {args.out}  scene: {args.scene}")
    if shadow_distance is not None:
        print(f"  the track's shadow range is {shadow_distance:g} m: shadows, tone mapping, bloom and motion "
              "blur are project-wide now (Project Settings); set the shadow distance there")
    print("Triangles: " + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())))
    print(f"  {len(mesh_entries)} meshes, {len(builder.cache)} materials, {len(textures.written)} textures")
    print(f"  {len(probes)} reflection probes, {camera_facing} camera-facing, {fixed} fixed")
    print(f"  pole {rounded(pole, 3)} yaw {yaw:.2f} (surface {'found' if ground is not None else 'missing'})")
    print(f"  surfaces: {', '.join(sorted(feedback.used))}")
    print("Materials:")
    for line in builder.report + terrain.report:
        print("  " + line)


if __name__ == "__main__":
    main()
