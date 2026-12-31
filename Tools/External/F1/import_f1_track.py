"""Import an F1 25 track (a Swofty launcher addon or one of the game's own) as a FoxEngine level.

Usage:
    python Tools/External/F1/import_f1_track.py <track> [--out DIR] [--scene FILE]
        [--name NAME] [--game DIR] [--session f1] [--cell-size M] [--max-texture-size N]
        [--track-only] [--layout MODULE]

<track> is the directory of one track addon, e.g. E:/Games/SwoftData/addons/pajko.delhi
(a manifest.json with track code, name and archive next to the .erp, with optional
external mip chains), or the code of a track of the base game, e.g. imola (its archives
are read together from --game). --game is the F1 25 install directory: textures shared
with the base game keep only their small inline mips (64-256 px) without it.

The counterpart of Tools/External/LMU/import_lmu_track.py, whose material, texture,
glTF and scene writers it uses; the EGO formats are read by ego_assets.py. --layout names
a module of this directory that rebuilds part of the track before it is baked, e.g.
zandvoort_plus (see rework.py); its result goes to its own directory and scene. Outputs
(default Projects/Showcase/Assets/Tracks/<Name>/ and Assets/Scenes/<name>.json):
    scenery_<x>_<z>.gltf   placed models that cast shadows, and trees
    ground_<x>_<z>.gltf    the ground, and models that cast no shadow
    <kind>_props.gltf      models placed at least --instance-from times or with several levels
                           of detail: each once with its placements (EXT_mesh_gpu_instancing) and
                           coarser levels (MSFT_lod), for the whole track
    <kind>_wide.gltf       geometry over 4 cells wide, kept whole
    collision.gltf         the game's physics terrain (road, kerbs, grass, gravel,
                           walls): collider only, every triangle names its surface
    surfaces.json          FoxSurfaces table of the physics material codes
    textures/*.dds         BC-compressed, full mip chains
    track.json             FoxTrack corridor (see build_track)
    <scene>                FoxLevel with a CarSpawn and a RaceControl on pole

Pipeline:
    worlds      <code>_common.wep and <code>_<session>.wep list the .layer files;
                every instance with a Model is placed by its row-vector matrix.
                Models draw their first LOD, or a later one where the placements of one
                model add up to too many triangles. Models of a base-game track without a
                transform stand where their model resource puts them (sponsor boards,
                distant woods). Terrain meshes come from the instances
                that carry a TerrainModel (TerrainRender, and PhysicsTerrain on most
                tracks): archives also hold unplaced terrain of the track they were
                built from. Its physics_*/sock_* materials are collision only, unless
                the addon gave them textures of its own (Istanbul Park's runoff).
    trees       SpeedTree models use their billboard LOD: a card outline of (side,
                up, u, v) vertices, which is the engine's cylindrical billboard.
    ground      terrain_4way materials -> <material>.foxmat: four world-tiled layers,
                the splat (blendMap) and the macro map as overlay. Other ground takes
                the macro map's colour per vertex (COLOR_0).
    materials   diffuse x tint; surface map R occlusion, G smoothness, B metallic,
                repacked to glTF occlusion/roughness/metallic; normal map; "mask"
                shaders cut out, "alpha" shaders blend (as mesh decals on the
                ground); world-space-mapped (WSM) textures keep their world X/Z
                scale through extras.fox.worldUV.
    collision   the physics terrain, not the visual meshes: it is what the game's
                cars drive on, and it is complete where the visuals are props.
    crowd       with --game: every placed spectator as a sprite (crowd.py).
The colour arithmetic follows the game's compiled shaders (shader_package_2025, DXIL):
squared tints on the ground, the macro map as a gain, the soft-light tree tints, the
road's tint, detail and rubber layers.
Not reproduced: pit crews, driver-name boards, video screens, light maps, dust, the
height-based part of the ground layers' blend, garage lights, animated props.

Frames: EGO world space equals glTF's (right-handed, Y up), so geometry is written as
stored; engine coordinates in track.json and the level are (x, y, -z).
"""

import argparse
import importlib
import json
import math
import re
import shutil
import sys
import tempfile
from collections import Counter
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import connected_components

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "LMU"))

from crowd import Crowd  # noqa: E402
from ego_assets import (EgoMaterial, Erp, ErpSet, Package, SurfaceLibrary, TerrainModel, read_bxml,  # noqa: E402
                        SubMesh, read_json, read_material_binding, read_mesh, read_model_levels, read_physics_terrain)
from import_lmu_track import PROJECT_ASSETS, project_path, rows, write_scene, write_track  # noqa: E402
from lmu_assets import (COOK_FORMATS, Material, Primitive, TextureSlot, TextureWriter, dds_info,  # noqa: E402
                        linear_to_srgb, load_rgba, material_slug, rounded, srgb_to_linear, write_gltf)

GENERATOR = "FoxEngine Tools/import_f1_track.py"
TO_ENGINE = np.array([1.0, 1.0, -1.0])
UP = np.array([0.0, 1.0, 0.0])

# Physics material code -> FoxSurfaces entry; None = wall (no wheel surface). What the codes
# mean was read off the visual materials above them; EGO's own grip numbers are in the game's
# database, not in the addon, so the values are those of the LMU tracks' matching surfaces.
GRASS = {"type": "grass", "grip": 0.45, "rollingResistance": 0.077143, "bump": [0.06, 2.2], "sink": 0.03,
         "legal": False}
GRAVEL = {"type": "gravel", "grip": 0.61, "rollingResistance": 0.222353, "bump": [0.1, 4.0], "sink": 0.035,
          "legal": False}
SMOOTH = [0.0002, 0.5]
SURFACES = {
    "SDT+": ("tarmac", {"type": "road", "grip": 0.99, "bump": SMOOTH}),
    "MKNG": ("marking", {"type": "road", "grip": 0.97, "bump": SMOOTH}),
    "DDT+": ("tarmac_runoff", {"type": "runoff", "grip": 0.95, "bump": SMOOTH, "legal": False}),
    "PDT+": ("tarmac_painted", {"type": "runoff", "grip": 0.93, "bump": SMOOTH, "legal": False}),
    "ASTR": ("astroturf", {"type": "runoff", "grip": 0.8, "bump": SMOOTH, "legal": False}),
    "RMBL": ("rumble", {"type": "kerb", "grip": 0.98, "sound": "rumble", "bump": [0.0005, 1.5],
                        "legal": False}),
    "BUMP": ("sausage", {"type": "kerb", "grip": 0.9, "sound": "rumble", "bump": [0.0005, 1.5],
                         "legal": False}),
    "RMBO": ("rumble_offtrack", {"type": "kerb", "grip": 0.95, "sound": "rumble", "bump": [0.0005, 1.5],
                                 "legal": False}),
    "CON+": ("concrete", {"type": "runoff", "grip": 0.93, "bump": SMOOTH, "legal": False}),
    "GRS+": ("grass", GRASS),
    "HDG+": ("gravel", GRAVEL),
    "SCON": None, "SMET": None, "DEFA": None, "WALL": None, "METL": None, "SIGN": None, "TYRW": None, "SPLA": None,
}

# Shaders without a surface to draw: sky, rain volumes, shadow proxies, text and video targets.
SKIP_SHADERS = re.compile(r"^(sky_dome|rainfall|object_shadowonly|object_driver_names|jumbotron|speedtree_billboard"
                          r"_lod_shadow|bulb_|drs_gate)")
COLLISION_MATERIALS = re.compile(r"(phys|physics|sock)_")
MASK_SHADERS = re.compile(r"mask|flag|fence|speedtree|foliage(?!_trunk)")
BLEND_SHADERS = re.compile(r"alpha|painted_line|track_blend|lt_decal$")
BASE_MAPS = ("sponsorMap", "diffuseMap", "albedoMap", "smoothTarmacMap", "roughTarmacMap", "layer2_albedoMap",
             "layer2AlbedoMap", "baseAlbedoMap")
NORMAL_MAPS = ("normalMap", "smoothNormalMap", "roughNormalMap", "layer2_normalMap", "baseNormalMap")
SURFACE_MAPS = ("surfaceMap", "layer2_surfaceMap")
# Kerbs: the rough maps are the clean paint, the smooth ones the same kerb covered in rubber.
KERB_SHADER = "track_local_blended_double"
# Straight-mode boards (2026 rules) share their spots with the DRS boards, which are kept.
STRAIGHT_MODE_BOARD = "/sp_brake_x_mode_"
TINTS = ("diffuseTint", "baseMapTint", "smoothTintColour", "layer2_tint")
SQUARED_TINTS = re.compile(r"terrain_|track_")
ROAD_SHADERS = re.compile(r"ts_|lt_")                 # the road families: base map in world space
PAINTED_ROAD = ("ts_sponsor", "lt_decal_albedo")      # ... with an opaque picture on it, in UV space
RIBBONS = ("ts_ribbon", "ts_off_ribbon", "lt_ribbon")
LT_RUBBER = 0.014                                     # albedo of rubbered-in road in the lt_ shaders
WATER = (0.012, 0.02, 0.018)
# Lakes a circuit only paints on its lakebeds: (metres of water over the bed, least share of
# the bed the aerial picture paints, least area in m2) and the water's colour at the shore.
LAKE_DEPTH, LAKE_PAINTED, LAKE_AREA = 0.8, 0.3, 150.0
LAKE_SHORE = (0.05, 0.062, 0.038)
# Sponsor boards: the picture lies on the second UV set, the material's other maps and the back
# of a sponsor_board (V over 1) on the first (sponsor_*.nefx2). It is not repeated: the spacers
# between two pictures lie past its edge and show the edge's colour.
SPONSORS = re.compile(r"sponsor_(board|detail|painted|screen)$")
# Clothes of the home crowd (share of the spectators, sRGB), which the game picks at run time.
FANS = {"zandvoort": (0.62, [(0.98, 0.42, 0.04), (0.93, 0.36, 0.03), (0.96, 0.48, 0.10), (0.88, 0.33, 0.05)])}
TWO_LAYERS = re.compile(r"terrain_(blended|grass)")   # diffuseMap and diffuse2Map mixed by the vertex colour
HEADROOM = 2.5          # vertex colours only darken: two-layer ground stores its texture this much brighter
TREE_VARIANTS = 3       # materials per tree, spread over its variation tints
RUBBER = 0.8            # how rubbered-in the road is, 0..1 (the game's session state)
FLAT_MACRO = 0.03       # a macro map varying less than this is a constant
# Tarmac converted from other games is authored for their dimmer shading (Road America's
# mean albedo is 0.25) and glares under a physical sun: its mean linear albedo is capped.
# Delhi's road parameters come out below any real asphalt instead.
TARMAC_TEXTURE = re.compile(r"asphalt|tarmac|tracksurface|road[a-z]?_")
TARMAC_ALBEDO = 0.1
RIBBON_ALBEDO = 0.04
SUN = {"elevation": 52.0, "color": [1.0, 0.96, 0.9]}
PLACEHOLDER_SIZE = 128  # the game's own collision textures are 64 px


# --------------------------------------------------------------------------- materials

def doubled(value):
    """EGO's 0.5-neutral gain maps and tints: sRGB decoding of twice the value, over 1 too."""
    value = 2.0 * np.asarray(value, np.float64)
    return np.where(value <= 0.04045, value / 12.92, ((np.maximum(value, 0) + 0.055) / 1.055) ** 2.4)


def sample(image, u, v):
    """Nearest texels of a tiling image."""
    height, width = image.shape[:2]
    return image[np.floor(v * height).astype(np.int64) % height, np.floor(u * width).astype(np.int64) % width]


class MaterialLibrary:
    """EGO materials baked to glTF metallic-roughness, cached per resource."""

    def __init__(self, erp, surfaces, textures):
        self.erp, self.surfaces, self.textures = erp, surfaces, textures
        self.cache, self.names, self.packed, self.sources = {}, set(), {}, {}
        self.macros, self.sidecars, self.albedo = {}, {}, {}
        self.missing = Counter()

    def source(self, name):
        """The EgoMaterial of a resource; None when it is absent or draws nothing."""
        if name not in self.sources:
            source = EgoMaterial(self.erp, name) if name in self.erp else None
            if source is None:
                self.missing[name] += 1
            elif SKIP_SHADERS.match(source.shader) or self._collision_only(source):
                source = None
            self.sources[name] = source
        return self.sources[name]

    def _collision_only(self, source):
        if not COLLISION_MATERIALS.match(source.name):
            return False
        path = self._texture(source, BASE_MAPS)
        return path is None or max(dds_info(path)[:2]) <= PLACEHOLDER_SIZE

    def get(self, name, ground=False, billboard=False, variant=0, ribbon=None, back=False):
        """glTF material; a blended material lying on the ground becomes a mesh decal.
        `variant` picks a tree's variation tint; `ribbon` describes a road mesh, see
        _ribbon_detail, a track_blend overlay's `strength`, or two-layer ground's mean
        vertex `weights`; `back` is the reverse of a sponsor board."""
        source = self.source(name)
        if source is None:
            return None
        decal = ground and self._alpha_mode(source) == "BLEND"
        key = (name, decal, billboard, variant if "variationTint1" in source.params else 0, ribbon is not None, back)
        if key not in self.cache:
            self.cache[key] = self._build(source, decal, billboard, variant, ribbon, back)
        return self.cache[key]

    def macro(self, source):
        """The macro map as linear RGBA gains, a constant RGB when it is flat, or None."""
        if source.name not in self.macros:
            path = self._texture(source, ("macroMap",))
            gain = None
            if path is not None:
                image = load_rgba(path)
                scale = source.value("macroScale", 1.0)
                rgb = 0.5 + scale * (image[..., :3] - 0.5)
                gain = (doubled(rgb.reshape(-1, 3).mean(axis=0)) if rgb.std(axis=(0, 1)).max() < FLAT_MACRO
                        else np.dstack([doubled(rgb), image[..., 3]]))
            self.macros[source.name] = gain
        return self.macros[source.name]

    @staticmethod
    def second_layer(source):
        """How the second layer of two-layer ground is reproduced: "vertex" when it is broad
        (tiled, or the aerial macro picture), "texture" when it is painted in UV space."""
        if not TWO_LAYERS.match(source.shader) or "diffuse2Map" not in source.textures:
            return None
        if source.value("diffuse2WSM", 0) or source.textures["diffuse2Map"] == source.textures.get("macroMap"):
            return "vertex"
        opaque = not BLEND_SHADERS.search(source.shader)
        return "texture" if opaque and not source.value("blendWSM", 0) else None

    @classmethod
    def aerial(cls, source, uv):
        """True for two-layer ground whose first layer and macro map are pictures of the
        whole area on the same UVs: they are combined per texel, see _aerial_ground."""
        return (cls.second_layer(source) == "vertex" and "macroMap" in source.textures
                and not source.value("diffuseWSM", 0) and not source.value("macroWSM", 0)
                and bool(np.allclose(uv[:, :2], uv[:, 2:], atol=1e-3)))

    @staticmethod
    def _layer_share(red, green, macro_alpha, blend):
        """The game's weight of the second layer; `green` hardens its edge."""
        hardness = 20 * green + 1
        return np.clip(hardness * (blend - 1) + (hardness + 1) * np.maximum(red, macro_alpha), 0, 1)

    def _layer(self, source, key, tint):
        """Linear colour of one ground layer's map under its squared tint."""
        return srgb_to_linear(load_rgba(self._texture(source, (key,)))[..., :3]) * source.color(tint) ** 2

    def _two_layer_gain(self, source, pos, uv, weights):
        """Colour of two-layer ground over that of its first layer, per vertex, / HEADROOM."""
        macro_path = self._texture(source, ("macroMap",))
        macro = np.tile([0.5, 0.5, 0.5, 0.0], (len(pos), 1))
        if macro_path is not None:
            at = pos[:, [0, 2]] * source.value("macroWSMScale", 1.0) if source.value("macroWSM", 0) else uv[:, 2:]
            macro = sample(load_rgba(macro_path), at[:, 0], at[:, 1])
        blend_path = self._texture(source, ("blendMap",))
        # The blend map is finer than the vertices: average the weight over its distribution.
        levels = [0.5] if blend_path is None else np.quantile(load_rgba(blend_path)[..., 0], np.arange(0.05, 1, 0.1))
        share = np.mean([self._layer_share(weights[:, 0], weights[:, 1], macro[:, 3], b) for b in levels],
                        axis=0)[:, None]
        first = np.maximum(self._layer(source, "diffuseMap", "diffuseTint").reshape(-1, 3).mean(axis=0), 1e-3)
        second = self._layer(source, "diffuse2Map", "diffuse2Tint")
        second = (second.reshape(-1, 3).mean(axis=0) if source.value("diffuse2WSM", 0)
                  else sample(second, uv[:, 0], uv[:, 1]))
        gains = [doubled(0.5 + source.value(key, 1.0) * (macro[:, :3] - 0.5)) for key in ("macroScale", "macro2Scale")]
        color = (first + (second - first) * share) * (gains[0] + (gains[1] - gains[0]) * share)
        return np.clip(color / first / HEADROOM, 0.0, 1.0)

    def _aerial_ground(self, mat, source, weights):
        """The colour of _two_layer_gain at the pictures' own resolution."""
        picture, macro = (load_rgba(self._texture(source, (key,))).astype(np.float32) for key in ("diffuseMap", "macroMap"))
        height, width = picture.shape[:2]
        tint = source.color("diffuseTint") ** 2
        second = self._layer(source, "diffuse2Map", "diffuse2Tint").reshape(-1, 3).mean(axis=0)
        blend_path = self._texture(source, ("blendMap",))
        levels = [0.5] if blend_path is None else np.quantile(load_rgba(blend_path)[..., 0], np.arange(0.05, 1, 0.1))
        scales = [source.value(key, 1.0) for key in ("macroScale", "macro2Scale")]
        columns = np.arange(width) * macro.shape[1] // width
        for row in range(0, height, 256):
            rows_ = slice(row, min(row + 256, height))
            over = macro[np.arange(rows_.start, rows_.stop) * macro.shape[0] // height][:, columns]
            share = np.mean([self._layer_share(weights[0], weights[1], over[..., 3], b) for b in levels], axis=0)[..., None]
            first = srgb_to_linear(picture[rows_][..., :3]) * tint
            gains = [doubled(0.5 + scale * (over[..., :3] - 0.5)) for scale in scales]
            color = (first + (second - first) * share) * (gains[0] + (gains[1] - gains[0]) * share)
            picture[rows_, :, :3] = linear_to_srgb(np.clip(color, 0, 1))
        picture[..., 3] = 1.0
        mat.base_color = TextureSlot(self.textures.encode(f"{mat.name}_base.dds", picture, cap=4096))

    def vertex_gain(self, name, pos, uv, weights):
        """Per-vertex colour of a ground material (COLOR_0), or None: the macro map's, and the
        second layer's of two-layer ground."""
        source = self.source(name)
        if weights is not None and self.second_layer(source) == "vertex":
            return None if self.aerial(source, uv) else self._two_layer_gain(source, pos, uv, weights)
        uv = uv[:, 2:]
        gain = self.macro(source)
        if gain is None or gain.ndim == 1 or source.shader.startswith("terrain_4way"):
            return None
        if source.value("macroWSM", 0):
            uv = pos[:, [0, 2]] * source.value("macroWSMScale", 1.0)
        color = sample(gain, uv[:, 0], uv[:, 1])[:, :3]
        if source.shader.startswith("ts_"):
            # The map is a coarse aerial picture: the verge's green reaches over the road's edges.
            color = np.repeat(color.mean(axis=1, keepdims=True), 3, axis=1)
        return np.clip(color, 0.0, 1.0)

    @staticmethod
    def _alpha_mode(source):
        if MASK_SHADERS.search(source.shader):
            return "MASK"
        return "BLEND" if BLEND_SHADERS.search(source.shader) else "OPAQUE"

    def _build(self, source, decal, billboard, variant=0, ribbon=None, back=False):
        stem = material_slug(source.name) + ("_decal" if decal else "") + ("_back" if back else "")
        name, suffix = stem, 2
        while name in self.names:
            name, suffix = f"{stem}_{suffix}", suffix + 1
        self.names.add(name)
        mat = Material(name)
        mat.alpha_mode = self._alpha_mode(source)
        if mat.alpha_mode == "MASK":
            mat.alpha_cutoff = round(min(0.9, max(0.1, source.value("alphaThreshold", 0.5))), 3)
        if decal:
            mat.decal_order = 0
        world = self._world_scale(source)
        if source.shader == "water":
            path = self._texture(source, ("diffuseMap",))  # the sea seen from above
            mat.base_color = (TextureSlot(self.textures.copy(path, cap=4096)) if path is not None
                              else self._solid_color("water_base.dds", WATER))
            self._waves(mat, source)
            return mat
        if SPONSORS.match(source.shader):
            self._sponsor(mat, source, back)
            return mat
        if source.shader == "track_blend":
            self._masked(mat, source, ribbon["strength"] if ribbon else 1.0)
        elif source.shader in ("ts_painted_line", "lt_decal"):
            self._paint(mat, source)
        elif ribbon and self.second_layer(source) == "texture":
            self._painted_ground(mat, source, ribbon["weights"])
        elif ribbon and ribbon.get("aerial"):
            self._aerial_ground(mat, source, ribbon["weights"])
        else:
            layered = bool(ribbon) and self.second_layer(source) == "vertex"
            self._base_color(mat, source, world.get("base"), variant, layered)
        if ribbon and source.shader in RIBBONS:
            self._ribbon_detail(mat, source, ribbon)
        if "vertextinted" in source.shader:
            mat.vertex_tint = "albedoAlphaMask"
        if source.shader == "terrain_4way_blend_grass":
            self._layers(mat, source)
        if billboard:
            mat.billboard = "cylindrical"
            mat.metal_rough = self._solid_mr(0.9, 0.0)
            return mat
        self._normal(mat, source, world.get("normal"))
        self._surface(mat, source, world.get("surface"))
        return mat

    def _solid_color(self, name, linear):
        return self.textures.solid(name, [int(v * 255 + 0.5) for v in linear_to_srgb(np.array(linear))] + [255])

    def _waves(self, mat, source):
        self._normal(mat, source, None)
        mat.metal_rough = self._solid_mr(0.06, 0.0)
        mat.water = mat.normal is not None

    def lake(self):
        """Material of the lakes place_lakes makes, darkened by their depth per vertex; its
        waves are those of the archive's own water."""
        source = next((s for s in map(self.source, self.erp.names("GfxMaterialRes")) if s and s.shader == "water"), None)
        mat = Material("lake_water")
        mat.base_color = self._solid_color("lake_water_base.dds", LAKE_SHORE)
        mat.metal_rough = self._solid_mr(0.06, 0.0)
        mat.vertex_tint = "multiply"
        if source is not None:
            self._waves(mat, source)
        return mat

    def _sponsor(self, mat, source, back):
        path = self._texture(source, ("backsideAlbedoMap",) if back else ("albedoMap",))
        if path is None:
            mat.base_color = self._solid_color(f"{mat.name}_base.dds", (0.18, 0.18, 0.18))
        elif back:
            mat.base_color = TextureSlot(self.textures.copy(path), 0, tuple(source.params.get("backsideUVScale", (1.0, 1.0))))
        else:
            screens = source.value("numSponsors", 1)  # a screen cycles through pictures stacked in V
            mat.base_color = TextureSlot(self.textures.copy(path, cap=4096), 1, (1.0, 1.0 / screens))
        for role, assign in (("normal", self._normal), ("surface", self._surface)):
            assign(mat, source, None)
            scale = tuple(source.params.get(f"{role}UVScale", (1.0, 1.0)))
            for slot in (mat.normal,) if role == "normal" else (mat.metal_rough, mat.occlusion):
                if isinstance(slot, TextureSlot):
                    slot.scale = scale

    @staticmethod
    def _world_scale(source):
        """{role: tiles per metre} of the maps a shader projects from world X/Z."""
        if ROAD_SHADERS.match(source.shader):
            if not source.value("baseMapWSM", 0):
                return {}
            scale = source.value("baseMapUScale", 1.0)
            roles = {"base": scale, "normal": scale, "surface": scale}
            if source.shader in PAINTED_ROAD:
                del roles["base"]
            return roles
        if source.shader in ("track_runoff", "track_surface"):
            scale = source.value("tarmacWSMScale", 0.5)
            return {"base": scale, "normal": scale}
        if source.shader == "track_blend":
            return {}
        if source.shader.startswith("terrain_4way"):
            if not source.value("layer2_wsm", 1):
                return {}
            scale = source.value("layer2_wsm_scale", 0.016) * source.value("layer2_uscale", 1.0)
            return {"base": scale, "normal": scale, "surface": scale}
        return {role: source.value(f"{key}WSMScale", 1.0)
                for role, key in (("base", "diffuse"), ("normal", "normal"), ("surface", "surface"))
                if source.value(f"{key}WSM", 0)}

    def _texture(self, source, keys):
        for key in keys:
            path = self.surfaces.dds(source.textures[key]) if key in source.textures else None
            if path is not None:
                return path
        return None

    @staticmethod
    def _slot(path, world):
        return TextureSlot(path, "world", (world, world)) if world else TextureSlot(path)

    def _paint(self, mat, source):
        """Road paint as a mesh decal: the paint only, the road below shows between it."""
        if source.shader == "lt_decal":
            path, prefix = self._texture(source, ("layer2AlbedoMap",)), "layer2Map"
            image = load_rgba(path)
            color = srgb_to_linear(image[..., :3]) * source.color("layer2MapTint")
            alpha = image[..., 3]
        else:
            path, prefix = self._texture(source, ("paintLineMap",)), "paintLineMap"
            image = load_rgba(path)
            color = image[..., :1] * srgb_to_linear(source.color("paintLineColour"))
            edge = np.clip(2 * image[..., 3] / max(source.value("paintLineFalloff", 1.0), 1e-3), 0, 1)
            alpha = edge * edge * (3 - 2 * edge)
        image = np.dstack([linear_to_srgb(np.clip(color, 0, 1)), alpha])
        scale = (source.value(f"{prefix}UScale", 1.0), source.value(f"{prefix}VScale", 1.0))
        mat.base_color = TextureSlot(self.textures.encode(f"{mat.name}_base.dds", image), 0, scale)

    def _painted_ground(self, mat, source, weights):
        """Two-layer ground whose second layer is a picture (white lines): the picture over
        the first layer's mean colour."""
        first = self._layer(source, "diffuseMap", "diffuseTint").reshape(-1, 3).mean(axis=0)
        second = self._layer(source, "diffuse2Map", "diffuse2Tint")
        blend_path, macro_path = (self._texture(source, (key,)) for key in ("blendMap", "macroMap"))
        v, u = (np.indices(second.shape[:2]) + 0.5) / np.array(second.shape[:2])[:, None, None]
        blend = 0.5 if blend_path is None else sample(load_rgba(blend_path), u, v)[..., 0]
        macro_alpha = 0.0 if macro_path is None else float(load_rgba(macro_path)[..., 3].mean())
        share = self._layer_share(weights[0], weights[1], macro_alpha, blend) * np.ones(second.shape[:2])
        color = first + (second - first) * share[..., None]
        image = np.dstack([linear_to_srgb(np.clip(color, 0, 1)), np.ones(color.shape[:2])])
        mat.base_color = TextureSlot(self.textures.encode(f"{mat.name}_base.dds", image))

    def _masked(self, mat, source, strength):
        """track_blend: one colour (skid marks, dust, gravel spill) through the mask map,
        whose UVs the mesh carries as its first set."""
        path = self._texture(source, BASE_MAPS)
        color = source.color("diffuseTint") ** 2
        if path is not None:
            color = color * srgb_to_linear(load_rgba(path)[..., :3]).reshape(-1, 3).mean(axis=0)
        mask = load_rgba(self._texture(source, ("maskMap",)))
        used = [k for k, channel in enumerate("RGBA") if source.value(f"useMask{channel}", 0)] or [0]
        alpha = np.clip(mask[..., used].max(axis=2) * strength * source.value("opacityMultiplier", 1.0), 0, 1)
        alpha = alpha ** (1 + source.value("maskTightness", 0.0))
        image = np.dstack([np.tile(linear_to_srgb(np.clip(color, 0, 1)), (*alpha.shape, 1)), alpha])
        scale = (source.value("maskUScale", 1.0), source.value("maskVScale", 1.0))
        mat.base_color = TextureSlot(self.textures.encode(f"{mat.name}_base.dds", image),
                                     "world" if source.value("maskWSM", 0) else 0, scale)

    def _two_tarmacs(self, source):
        """track_surface's rough and smooth tarmac, mixed as much as the macro map's and the
        grip map's alphas say on average; None when they do not match in size."""
        rough, smooth = (self._texture(source, (key,)) for key in ("roughTarmacMap", "smoothTarmacMap"))
        if rough is None or smooth is None or dds_info(rough)[:2] != dds_info(smooth)[:2]:
            return None
        macro, grip = (self._texture(source, (key,)) for key in ("macroMap", "gripMap"))
        macro, grip = (0.5 if p is None else float(load_rgba(p)[..., 3].mean()) for p in (macro, grip))
        share = min(1.0, max(0.0, grip * min(1.0, 2 * macro) + max(0.0, 2 * macro - 1)))
        first = self._layer(source, "roughTarmacMap", "roughTintColour")
        color = first + (self._layer(source, "smoothTarmacMap", "smoothTintColour") - first) * share
        return np.dstack([linear_to_srgb(np.clip(color, 0, 1)), np.ones(color.shape[:2])])

    def _base_color(self, mat, source, world, variant=0, layered=False):
        tint = source.color(next((k for k in TINTS if k in source.params), None))
        if source.shader == "lt_decal_albedo":
            tint = source.color("layer2MapTint")
        elif source.shader == "ts_sponsor":
            tint = np.ones(3)
        elif source.shader == KERB_SHADER:
            tint = source.color("roughTintColour")
        path = self._texture(source, ("roughTarmacMap",) if source.shader == KERB_SHADER else BASE_MAPS)
        blended = self._two_tarmacs(source) if source.shader == "track_surface" else None
        if blended is not None:
            tint = np.ones(3)
        cutoff = mat.alpha_cutoff if mat.alpha_mode == "MASK" else None
        if path is not None and "variationTint1" in source.params:
            image = self._leaf_tint(source, load_rgba(path), (variant + 0.5) / TREE_VARIANTS)
            mat.base_color = self._slot(self.textures.encode(f"{mat.name}_base.dds", image, cutoff=cutoff), world)
            return
        if SQUARED_TINTS.match(source.shader):
            tint = tint * tint
        if source.shader in RIBBONS:
            tint = tint * doubled(source.params.get("roughTarmacTint", (0.5, 0.5, 0.5)))
        macro = self.macro(source)
        if macro is not None and macro.ndim == 1 and not layered:
            tint = tint * macro
        if path is not None and (source.shader in RIBBONS or TARMAC_TEXTURE.search(path.stem)):
            image = load_rgba(path) if blended is None else blended
            mean = max(float((srgb_to_linear(image[..., :3]) * tint).mean()), 1e-6)
            low = RIBBON_ALBEDO if source.shader in RIBBONS or source.shader == "track_surface" else 0.0
            self.albedo[mat.name] = min(max(mean, low), TARMAC_ALBEDO)
            tint = tint * self.albedo[mat.name] / mean
        if layered:
            tint = tint * HEADROOM
        if path is None:
            rgb = [int(v * 255 + 0.5) for v in linear_to_srgb(0.18 * tint)]
            mat.base_color = self.textures.solid(f"{mat.name}_base.dds", rgb + [255])
            return
        opacity = self._texture(source, ("alphaMap",)) if source.shader.startswith("terrain_4way") else None
        if (blended is None and opacity is None and np.allclose(tint, 1.0, atol=0.02)
                and dds_info(path)[3] in COOK_FORMATS):
            mat.base_color = self._slot(self.textures.copy(path, cutoff), world)
            return
        image = load_rgba(path) if blended is None else blended
        if "vertextinted" in source.shader:
            tint = 1 + (tint - 1) * image[..., 3:]  # the tint, too, only colours what the alpha marks
        image[..., :3] = linear_to_srgb(np.clip(srgb_to_linear(image[..., :3]) * tint, 0, 1))
        if opacity is not None:
            v, u = (np.indices(image.shape[:2]) + 0.5) / np.array(image.shape[:2])[:, None, None]
            image[..., 3] = sample(load_rgba(opacity), u * source.value("alpha_scale_u", 1.0),
                                   v * source.value("alpha_scale_v", 1.0))[..., 0]
        mat.base_color = self._slot(self.textures.encode(f"{mat.name}_base.dds", image, cutoff=cutoff), world)

    def _leaf_tint(self, source, image, variation):
        """SpeedTree's per-tree colour: leaves (mask B) soft-lit by a blend of three tints."""
        low, middle, high = (np.array(source.params[f"variationTint{k}"]) for k in (1, 2, 3))
        first = low + (middle - low) * min(1.0, 2 * variation)
        second = middle + (high - middle) * max(0.0, 2 * variation - 1)
        tint = first + (second - first) * variation
        base = srgb_to_linear(image[..., :3])
        soft = base * (base + 2 * (1 - base) * tint)
        strength = np.full(base.shape[:2], source.value("variationStrength", 1.0))
        mask_path = self._texture(source, ("maskMap",))
        if mask_path is not None:
            mask = load_rgba(mask_path)
            rows_, columns = np.indices(base.shape[:2])
            strength *= sample(mask, columns / base.shape[1], rows_ / base.shape[0])[..., 2] > 0.1
        image[..., :3] = linear_to_srgb(np.clip(base + (soft - base) * strength[..., None], 0, 1))
        return image

    def _ribbon_detail(self, mat, source, ribbon):
        """A road's detail and rubber layers as one tiling detail albedo (0.5 = neutral).
        `ribbon`: `detail` 0..1 is the detail's vertex weight (ts_: times 3 it picks the
        map's channel), `skids` the rubber's, `offset` the rubber UV minus the road UV."""
        lt = source.shader.startswith("lt_")
        detail_key, skids_key = ("broadMap", "skidMap") if lt else ("detail", "skids")
        detail_path = self._texture(source, ("broadMapAlbedo" if lt else "detailAlbedoMap",))
        if detail_path is None or source.value("broadMapWSM" if lt else "detailMapWSM", 0):
            return
        detail = load_rgba(detail_path)[..., :3]
        skids_path = None
        if ribbon["skids"] > 0.02:
            skids_path = self._texture(source, ("skidMap" if lt else "racingSkidsMap",))
        scale = np.array([source.value(f"{detail_key}UScale", 1.0), source.value(f"{detail_key}VScale", 1.0)])
        tile, repeat = scale, np.ones(2)
        if skids_path is not None:
            # One texture, so the detail's tiling snaps to a multiple of the rubber's.
            tile = np.array([source.value(f"{skids_key}UScale", 1.0), source.value(f"{skids_key}VScale", 1.0)])
            repeat = np.maximum(1, np.rint(scale / tile))
        size = 2048
        y, x = (np.indices((size, size)) + 0.5) / size
        turned = lt and source.value("verticalUv", 0)

        def layer(image, u, v):
            return sample(image, v, u) if turned else sample(image, u, v)

        texel = layer(detail, x * repeat[0], y * repeat[1])
        if lt:
            base = self.albedo[mat.name]
            soft_light = base + 2 * (1 - base) * srgb_to_linear(texel).mean(axis=2)
            gain = 1 + (soft_light - 1) * source.value("broadMapColourIntensity", 1.0) * ribbon["detail"]
        else:
            texel = 2 * texel
            first, second, third = (np.clip(3 * ribbon["detail"] - k, 0, 1) for k in range(3))
            strength = source.value("detailStrength", 1.0)
            gain = 1 + (texel[..., 0] - 1) * strength * first * (1 - second)
            gain += (texel[..., 1] - gain) * strength * second * (1 - third)
            gain += (texel[..., 2] - gain) * strength * third
        if skids_path is not None:
            streaks = layer(load_rgba(skids_path), x + (ribbon["offset"][0] - 0.5) * tile[0] + 0.5,
                            y + ribbon["offset"][1] * tile[1])
            if lt:
                amount = RUBBER * ribbon["skids"]
                rubber = np.max([streaks[..., k] * np.clip((amount - k * 0.33) * 3.03, 0, 1) for k in range(3)], axis=0)
                # Rubber fills the stones from the top: it shows where it exceeds the base map's depth.
                depth = 1 - float(load_rgba(self._texture(source, ("baseAlbedoMap",)))[..., 3].mean())
                rubber = np.clip((rubber * source.value("skidHeight", 1.0) - depth)
                                 * (source.value("skidHeightContrast", 0.0) + 1) + depth, 0, 1)
                gain += (LT_RUBBER / base - gain) * rubber
            else:
                gain *= 1 - ((1 - source.value("skidsDarkeningAmount", 1.0)) * RUBBER * ribbon["skids"]
                             * streaks[..., 0])
        grey = linear_to_srgb(np.clip(0.5 * gain, 0, 1))
        image = np.dstack([grey, grey, grey, np.ones_like(grey)])
        mat.detail_albedo = TextureSlot(self.textures.encode(f"{mat.name}_detail.dds", image), 0, tuple(tile))
        mat.detail_albedo_neutral = 0.5

    def _layers(self, mat, source):
        """terrain_4way_blend_grass as a FoxMaterial terrain sidecar."""
        splat = self._texture(source, ("blendMap",))
        layers, weights = [], []
        for k in range(1, 5):
            path = self._texture(source, (f"layer{k}_albedoMap",))
            if path is None:
                break
            image = load_rgba(path)
            tint = source.color(f"layer{k}_tint")
            # The overlay can only darken: it holds half the macro gain, the layers twice their colour.
            image[..., :3] = linear_to_srgb(np.clip(2 * srgb_to_linear(image[..., :3]) * tint * tint, 0, 1))
            if source.value(f"layer{k}_wsm", 1):
                layer = {"albedo": self.textures.encode(f"{mat.name}_layer{k}.dds", image),
                         "worldScale": round(source.value(f"layer{k}_wsm_scale", 0.032)
                                             * source.value(f"layer{k}_uscale", 1.0), 6)}
            else:  # the aerial picture, laid out like the splat and macro maps
                layer = {"albedo": self.textures.encode(f"{mat.name}_layer{k}.dds", image, cap=4096), "uvSet": 1}
            normal = self._texture(source, (f"layer{k}_normalMap",))
            if normal is not None and not normal.stem.startswith("blank_"):
                layer["normal"] = self.textures.copy(normal)
            layers.append(layer)
            weights.append(source.value(f"layer{k}_macro_weight", 1.0))
        macro = self.macro(source)
        if len(layers) < 2 or splat is None or macro is None:
            return
        gain = macro[..., :3] if macro.ndim == 3 else np.tile(macro, (4, 4, 1))
        gain = 1 + (gain - 1) * float(np.mean(weights[1:]))
        overlay = np.dstack([linear_to_srgb(np.clip(0.5 * gain, 0, 1)), np.ones(gain.shape[:2])])
        file_name = f"{mat.name}.foxmat"
        self.sidecars[file_name] = {
            "format": "FoxMaterial", "version": 1, "type": "terrain", "layers": layers,
            "albedoAlphaIsRoughness": False,
            "splat": {"texture": self.textures.copy(splat), "uvSet": 1,
                      "uvScale": [source.value("blend_uscale", 1.0), source.value("blend_vscale", 1.0)]},
            "overlay": {"texture": self.textures.encode(f"{mat.name}_macro.dds", overlay), "uvSet": 1,
                        "uvScale": [source.value("macro_uscale", 1.0), source.value("macro_vscale", 1.0)],
                        "strength": 1.0},
            "roughnessScale": 0.95}
        mat.foxmat = file_name

    def write_sidecars(self, out):
        for file_name, document in sorted(self.sidecars.items()):
            (out / file_name).write_text(json.dumps(document, indent=2) + "\n", encoding="ascii", newline="\n")

    def _normal(self, mat, source, world):
        path = self._texture(source, ("roughNormalMap",) if source.shader == KERB_SHADER else NORMAL_MAPS)
        if path is not None and not path.stem.startswith("blank_"):
            mat.normal = self._slot(self.textures.copy(path), world)

    def _surface(self, mat, source, world):
        path = self._texture(source, SURFACE_MAPS)
        # A track ribbon's smoothness is modulated by detail and wetness maps that are not
        # reproduced; alone it reads as wet tarmac.
        if path is None or ROAD_SHADERS.match(source.shader):
            mat.metal_rough = self._solid_mr(0.85, 0.0)
            return
        if path not in self.packed:
            image = load_rgba(path)
            if path.stem.startswith("blank_"):
                # EGO's placeholders say "smoothness 0"; fully rough reads chalky at grazing sun.
                smooth, metal = image[..., 1].mean(), image[..., 2].mean()
                self.packed[path] = (self._solid_mr(min(0.9, 1.0 - smooth), metal), False)
            else:
                image[..., 1] = 1.0 - image[..., 1]
                image[..., 3] = 1.0
                self.packed[path] = (self.textures.encode(f"{path.stem}_orm.dds", image), True)
        texture, occlusion = self.packed[path]
        mat.metal_rough = self._slot(texture, world if occlusion else None)
        if occlusion:
            mat.occlusion = self._slot(texture, world)

    def _solid_mr(self, roughness, metallic):
        r, m = int(roughness * 255 + 0.5), int(metallic * 255 + 0.5)
        return self.textures.solid(f"solid_mr_{r:02x}{m:02x}.dds", [255, r, m, 255])


# --------------------------------------------------------------------------- geometry

def placement(matrix):
    """(translation, quaternion xyzw, scale) of a row-vector matrix, a mirrored one with a
    negative X scale; None when it shears, which the three cannot express."""
    linear = matrix[:3, :3]
    scale = np.linalg.norm(linear, axis=1)
    if scale.min() < 1e-6:
        return None
    axes = linear / scale[:, None]
    if np.abs(axes @ axes.T - np.eye(3)).max() > 1e-3:
        return None
    if np.linalg.det(axes) < 0:
        axes[0], scale[0] = -axes[0], -scale[0]
    # axes[i] is where the i-th axis goes: the transpose of the column-vector rotation.
    trace = np.trace(axes)
    if trace > 0:
        quaternion = np.array([axes[1, 2] - axes[2, 1], axes[2, 0] - axes[0, 2], axes[0, 1] - axes[1, 0], trace + 1])
    else:
        i = int(np.argmax(np.diag(axes)))
        j, k = (i + 1) % 3, (i + 2) % 3
        quaternion = np.zeros(4)
        quaternion[i] = 1 + axes[i, i] - axes[j, j] - axes[k, k]
        quaternion[j], quaternion[k] = axes[i, j] + axes[j, i], axes[i, k] + axes[k, i]
        quaternion[3] = axes[j, k] - axes[k, j]
    return matrix[3, :3].copy(), quaternion / np.linalg.norm(quaternion), scale


class CellGrid:
    """Output files {stem: (kind, {material name: Primitive})}, see import_lmu_track.CellGrid,
    and `props` {kind: {key: (levels, distances, [placement])}}: the models the engine draws
    instanced, `levels` holding the Primitives of each level of detail."""

    WIDE_CELLS = 4
    WORLD_LIMIT = 50000.0  # two Road America props ship garbage vertices up to 1e37 m away

    def __init__(self, cell_size):
        self.cell_size, self.files, self.props, self.triangles = cell_size, {}, {}, Counter()
        self.low, self.high = np.full(3, np.inf), np.full(3, -np.inf)

    def _drawn(self, pos, tris, flat=False):
        """The triangles worth drawing: no garbage, and only a billboard may be `flat`."""
        tris = tris[(np.abs(pos[tris]) < self.WORLD_LIMIT).all(axis=(1, 2))]
        if flat:
            return tris
        a, b, c = (pos[tris[:, k]] for k in range(3))
        return tris[np.linalg.norm(np.cross(b - a, c - a), axis=1) > 1e-12]

    def _grow(self, points):
        low, high = points.min(axis=0), points.max(axis=0)
        self.low, self.high = np.minimum(self.low, low), np.maximum(self.high, high)
        return low, high

    def add_prop(self, kind, key, where, matrix, levels, distances):
        """One more placement `where` (see placement, of `matrix`) of the model `key`.
        `levels()` gives its levels of detail, lists of (material, (pos, nrm, uv, uv_b, tangent,
        bitangent, tris, color)) in its own space; it is called the first time only."""
        props = self.props.setdefault(kind, {})
        if key not in props:
            built, corners = [], None
            for level in levels():
                prims = {}
                for mat, (pos, nrm, uv, uv_b, tangent, bitangent, tris, color) in level:
                    tris = self._drawn(pos, tris)
                    if not len(tris):
                        continue
                    prims.setdefault(mat.name, Primitive(mat)).add(pos, nrm, uv, uv_b, uv_b, tangent, bitangent, tris,
                                                                   color=color)
                    if not built:
                        used = pos[np.unique(tris)]
                        corners = used if corners is None else np.vstack([corners, used])
                if not prims:
                    break  # nothing to draw from this distance on
                built.append(list(prims.values()))
            if built:
                low, high = corners.min(axis=0), corners.max(axis=0)
                corners = np.array([[(low, high)[i >> k & 1][k] for k in range(3)] for i in range(8)])
            props[key] = built, distances[:len(built)], [], corners
        built, _, placements, corners = props[key]
        if not built:
            return
        self._grow(corners @ matrix[:3, :3] + matrix[3, :3])
        placements.append(where)

    def add(self, kind, mat, pos, nrm, uv, uv_b, tangent, bitangent, tris, offsets=None, color=None):
        tris = self._drawn(pos, tris, offsets is not None)
        if not len(tris):
            return
        used = pos[tris]
        low, high = self._grow(used.reshape(-1, 3))
        extent = max(high[0] - low[0], high[2] - low[2])
        if extent > self.WIDE_CELLS * self.cell_size:
            parts = [(f"{kind}_wide", tris)]
        elif extent < 0.25 * self.cell_size:
            # Small props stay in one piece: splitting them only repeats vertices.
            x, z = np.floor((low + high)[[0, 2]] / 2 / self.cell_size).astype(int)
            parts = [(f"{kind}_{x}_{z}", tris)]
        else:
            cells = np.floor(used.mean(axis=1)[:, [0, 2]] / self.cell_size).astype(np.int64)
            parts = [(f"{kind}_{x}_{z}", tris[(cells == (x, z)).all(axis=1)]) for x, z in np.unique(cells, axis=0)]
        for stem, faces in parts:
            prims = self.files.setdefault(stem, (kind, {}))[1]
            prims.setdefault(mat.name, Primitive(mat)).add(pos, nrm, uv, uv_b, uv_b, tangent, bitangent, faces,
                                                           color=color, billboard=offsets)
        self.triangles[kind] += len(tris)


def lies_flat(pos, tris):
    """True for ground: nearly all of the area faces up, over more than a prop's size."""
    a, b, c = (pos[tris[:, k]] for k in range(3))
    normal = np.cross(b - a, c - a)
    area = np.linalg.norm(normal, axis=1).sum()
    return area > 200.0 and normal[:, 1].sum() > 0.8 * area


class ModelLibrary:
    """Drawn submeshes per model resource. `placements` ({idf: count}) decides the LOD: a
    model whose copies exceed MODEL_BUDGET triangles steps down, but never to an LOD that
    keeps less than MIN_DETAIL of the first one's triangles."""

    MODEL_BUDGET, MIN_DETAIL = 400_000, 0.15

    def __init__(self, erp, placements):
        self.erp, self.placements, self.cache = erp, placements, {}

    def get(self, model):
        """The drawn submeshes."""
        return self.levels(model)[0][0]

    def levels(self, model):
        """([submeshes of the drawn level, of the next coarser one, ...], [distance in metres
        up to which the game draws each])."""
        idf = model.split("?")[0]
        if idf not in self.cache:
            self.cache[idf] = self._load(idf)
        return self.cache[idf]

    def _load(self, idf):
        count = 0
        while f"{idf}?lod={count}&mesh" in self.erp:
            count += 1
        if not count:
            return [[]], [0.0]
        nodes = read_model_levels(self.erp, idf)
        nodes += [(nodes[-1][0] if nodes else 0.0, np.eye(4))] * (count - len(nodes))

        def read(level):
            """Its submeshes in the model's space: each level's node has its own transform."""
            matrix, moved, out = nodes[level][1], {}, []
            still = np.allclose(matrix, np.eye(4), atol=1e-5)
            for sub in read_mesh(self.erp, f"{idf}?lod={level}&mesh"):
                if not still:
                    turn = {"position": lambda v: v[:, :3] @ matrix[:3, :3] + matrix[3, :3],
                            "normal": lambda v: v[:, :3] @ np.linalg.inv(matrix[:3, :3]).T,
                            "tangent": lambda v: np.column_stack([v[:, :3] @ matrix[:3, :3], v[:, 3:]])}
                    streams = {}
                    for key, values in sub.streams.items():
                        if key[0] in turn:
                            known = moved.get(id(values))
                            if known is None:  # keeping `values` keeps its id taken
                                known = moved[id(values)] = values, turn[key[0]](values)
                            values = known[1]
                        streams[key] = values
                    sub = SubMesh(sub.slot, streams, sub.tris)
                out.append(sub)
            return out

        if "/spt_trees/" in idf and count > 1:
            cards = [s for s in read(count - 1) if s.slot.endswith("billboard")]
            if cards:
                return [cards], [nodes[-1][0]]
        drawn, first = read(0), 0
        full = triangles = sum(len(s.tris) for s in drawn)
        coarser = {}
        for level in range(1, count):
            coarser[level] = read(level)
            if first < level - 1 or triangles * self.placements[idf] <= self.MODEL_BUDGET:
                continue
            triangles = sum(len(s.tris) for s in coarser[level])
            if triangles >= self.MIN_DETAIL * full:
                drawn, first = coarser[level], level
        levels = [drawn]
        for level in range(first + 1, count):
            if any(("position", 0) not in s.streams for s in coarser[level]):
                break  # camera-facing cards, which only the trees' own level draws
            levels.append(coarser[level])
        return levels, [nodes[k][0] for k in range(first, first + len(levels))]


def uv_sets(streams, count):
    """(first, second) UV set: a four-component stream carries both."""
    first = streams.get(("texcoord", 0), np.zeros((count, 4)))
    second = streams.get(("texcoord", 1), first[:, 2:] if first.shape[1] == 4 else first)
    return first[:, :2], second[:, :2]


def cut_at_edges(streams, tris):
    """(streams, tris) with the triangles that cross a side edge of the picture, U 0 or 1 of the
    second UV set, cut along it."""
    for edge in (0.0, 1.0):
        u = streams["texcoord", 1][:, 0] - edge
        crossing = (u[tris].min(axis=1) < -0.001) & (u[tris].max(axis=1) > 0.001)
        if not crossing.any():
            continue
        count, sources, pieces = len(u), [], []  # sources: (vertex, vertex, share of the second)
        for tri in tris[crossing]:
            for side in (-1, 1):
                corners = []
                for a, b in zip(tri, np.roll(tri, -1)):
                    if u[a] * side >= 0:
                        corners.append((a, a, 0.0))
                    if u[a] * u[b] < 0:
                        corners.append((a, b, u[a] / (u[a] - u[b])))
                first = count + len(sources)
                sources += corners
                pieces += [(first, first + k, first + k + 1) for k in range(1, len(corners) - 1)]
        a, b = (np.array([s[k] for s in sources]) for k in (0, 1))
        share = np.array([s[2] for s in sources])[:, None]
        streams = {key: np.vstack([v, v[a] + (v[b] - v[a]) * share]) for key, v in streams.items()}
        tris = np.vstack([tris[~crossing], np.array(pieces, dtype=tris.dtype)])
    return streams, tris


def clamped(uv, tris):
    """`uv` with the triangles that lie past the picture's side edges drawn onto the edge."""
    u = uv[tris, 0]
    outside = (u.min(axis=1) > 0.999) | (u.max(axis=1) < 0.001)
    kept = np.ones(len(uv), bool)
    kept[tris[outside]] = False
    kept[tris[~outside]] = True
    out = uv.copy()
    out[~kept, 0] = np.clip(uv[~kept, 0], 0.002, 0.998)
    return out


def place_model(grid, materials, levels, binding, matrix, casts_shadow, model=None, distances=()):
    """Adds one placed model, given as its `levels` of detail (see ModelLibrary). `model`
    names one to instance: its solid and cutout submeshes are kept once, with all levels and a
    list of placements. Blended ones are baked all the same: the engine sorts them, one draw
    per placement."""
    linear, origin = matrix[:3, :3], matrix[3, :3]
    mirrored = np.linalg.det(linear) < 0
    variant = int(abs(origin[0]) * 7.3 + abs(origin[2]) * 3.1) % TREE_VARIANTS
    where = placement(matrix) if model else None

    def drawn(submeshes):
        """(submesh, its triangles, material name, back of a board) of what has a surface."""
        for sub in submeshes:
            name = binding.get(sub.slot)
            source = materials.source(name) if name else None
            if source is None:
                continue
            if source.shader != "sponsor_board":
                yield sub, sub.tris, name, False
                continue
            back = sub.streams["texcoord", 0][sub.tris, 1].max(axis=1) > 1.02
            for side in (False, True):
                if (back == side).any():
                    yield sub, sub.tris[back == side], name, side

    def shape(sub, tris, mat, placed=False):
        """(pos, nrm, uv, uv_b, tangent, bitangent, tris, color) in the model's space, or as
        `placed` by the matrix."""
        s = sub.streams
        sponsor = SPONSORS.match(materials.source(binding[sub.slot]).shader) and ("texcoord", 1) in s
        if sponsor:
            s, tris = cut_at_edges(s, tris)
        count = len(s["position", 0])
        pos = s["position", 0][:, :3]
        normal = s.get(("normal", 0), np.tile(UP, (count, 1)))[:, :3]
        stored = s.get(("tangent", 0), np.tile([1.0, 0.0, 0.0, 1.0], (count, 1)))
        tangent, handedness = stored[:, :3], np.where(stored[:, 3:] < 0, -1.0, 1.0)
        if placed:
            pos, normal, tangent = pos @ linear + origin, normal @ np.linalg.inv(linear).T, tangent @ linear
            if mirrored:  # winding and handedness both follow the matrix
                tris, handedness = tris[:, ::-1], -handedness
        color = srgb_to_linear(s.get(("color", 0), np.ones((count, 4)))[:, :3]) if mat.vertex_tint else None
        uv, uv_b = uv_sets(s, count)
        if sponsor:
            uv_b = clamped(uv_b, tris)
        return pos, normal, uv, uv_b, tangent, np.cross(normal, tangent) * handedness, tris, color

    kinds, flats, instanced = {}, {}, {}
    for sub, tris, name, back in drawn(levels[0]):
        s = sub.streams
        if ("position", 0) not in s:
            if ("texcoord", 0) in s and sub.slot.endswith("billboard"):
                frames = materials.source(name).value("numFrames", 1)
                place_billboard(grid, materials.get(name, billboard=True, variant=variant), s, tris, linear,
                                origin, frames)
            continue
        flat = flats[sub.slot] = lies_flat(s["position", 0][:, :3] @ linear + origin, tris[:, ::-1] if mirrored else tris)
        kind = kinds[sub.slot] = "ground" if flat or not casts_shadow else "scenery"
        mat = materials.get(name, ground=flat, variant=variant, back=back)
        if where and mat.alpha_mode != "BLEND":
            instanced.setdefault(kind, []).append(mat.name)
            continue
        *streams, color = shape(sub, tris, mat, placed=True)
        grid.add(kind, mat, *streams, color=color)

    for kind, names in instanced.items():
        def build(kind=kind):
            other = "scenery" if casts_shadow else "ground"  # of a slot only a coarser level has
            for level in levels:
                out = []
                for sub, tris, name, back in drawn(level):
                    if kinds.get(sub.slot, other) != kind:
                        continue
                    mat = materials.get(name, ground=flats.get(sub.slot, False), variant=variant, back=back)
                    if mat.alpha_mode != "BLEND":
                        out.append((mat, shape(sub, tris, mat)))
                yield out
        grid.add_prop(kind, (model, tuple(names)), where, matrix, build, distances)


def place_billboard(grid, mat, streams, tris, linear, origin, frames):
    """A tree card: all vertices at the base point, (side, up) offsets scaled by the
    placement. The texture holds `frames` views side by side, 360 degrees around the
    tree; each tree keeps the one its yaw selects."""
    card, uv = streams["texcoord", 0], streams["texcoord", 1]
    view = int(math.atan2(linear[0, 2], linear[0, 0]) / (2 * math.pi) * frames) % frames
    uv = (uv + [view, 0.0]) / [frames, 1.0]
    count = len(card)
    scale = np.linalg.norm(linear, axis=1)
    offsets = card[:, :2] * [max(scale[0], scale[2]), scale[1]]
    pos = np.tile(origin, (count, 1))
    flat = np.tile([1.0, 0.0, 0.0], (count, 1))
    grid.add("scenery", mat, pos, np.tile(UP, (count, 1)), uv, uv, flat, np.cross(UP, flat), tris, offsets)


@dataclass(eq=False)
class GroundPart:
    """The triangles of one terrain model drawn with one material, in EGO world space:
    `maps` are its (n, 4) UV streams, `weights` its vertex weights or None."""
    material: str
    pos: np.ndarray
    normal: np.ndarray
    tangent: np.ndarray
    maps: list
    weights: np.ndarray
    tris: np.ndarray


def read_ground(materials, erp, model, binding):
    """GroundParts of a terrain model."""
    terrain = TerrainModel(erp, model)
    for index, slot_name in enumerate(terrain.materials):
        tris = terrain.triangles(index)
        name = binding.get(slot_name, slot_name)
        if not len(tris) or materials.source(name) is None:
            continue
        slots = terrain.slots[index]
        if len(slots) < 4:  # an interleaved water sheet (Hockenheim's pond), layout unknown
            continue
        floats = [terrain.stream(s).copy() for s in slots[:3]]
        pos = floats[0][:, :12].copy().view("<f4").astype(np.float64)
        normal, tangent = (f[:, :8].copy().view("<f2").astype(np.float64)[:, :4] for f in floats[1:])
        maps = [terrain.stream(s).copy().view("<f4" if terrain.strides[s] == 16 else "<f2").astype(np.float64)
                for s in slots[3:] if terrain.strides[s] in (8, 16)]
        weights = next((terrain.stream(s) / 255 for s in slots[3:] if terrain.strides[s] == 4), None)
        yield GroundPart(name, pos, normal, tangent, maps, weights, tris)


def place_ground(grid, materials, part):
    pos, normal, tangent, maps, weights, tris = (part.pos, part.normal, part.tangent, part.maps, part.weights,
                                                 part.tris)
    uv, ribbon = maps[0], None
    source = materials.source(part.material)
    shader = source.shader
    if weights is not None and materials.second_layer(source):
        ribbon = {"weights": weights[np.unique(tris)].mean(axis=0), "aerial": materials.aerial(source, uv)}
    elif weights is not None and (shader in RIBBONS or shader == "track_blend"):
        if shader == "track_blend":
            # The vertex weight fades the overlay out; the engine has none, so faint triangles go.
            tris = tris[weights[tris, 2].max(axis=1) > 0.1]
            if not len(tris):
                return
            ribbon = {"strength": float(weights[np.unique(tris), 2].mean())}
            uv = np.column_stack([maps[-1][:, :2], uv[:, 2:]])
        else:
            used = np.unique(tris)
            tint = weights[used].mean(axis=0)
            ribbon = {"detail": tint[3], "skids": tint[1], "offset": (maps[-1] - uv)[used, :2].mean(axis=0)}
    mat = materials.get(part.material, ground=True, ribbon=ribbon)
    color = materials.vertex_gain(part.material, pos, uv, weights)
    if color is not None:
        mat.vertex_tint = "multiply"
    bitangent = np.cross(normal[:, :3], tangent[:, :3]) * np.where(tangent[:, 3:] < 0, -1.0, 1.0)
    grid.add("ground", mat, pos, normal[:, :3], uv[:, :2], uv[:, 2:], tangent[:, :3], bitangent, tris, color=color)


def place_lakes(grid, materials, terrain):
    """Water over the lakebeds the ground has but the game only paints: flat floors at its
    lowest level that lie under its aerial layer. Returns how many."""
    painted = [part for part in terrain if materials.source(part.material).shader == "terrain_4way_blend_grass"]
    bed_layer = next((k for part in painted for k in range(1, 5)
                      if not materials.source(part.material).value(f"layer{k}_wsm", 1)), None)
    if bed_layer is None:
        return 0
    corners = np.concatenate([part.pos[part.tris] for part in painted])
    aerial = np.concatenate([np.full(len(part.tris), not materials.source(part.material).value(f"layer{bed_layer}_wsm", 1))
                             for part in painted])
    middle = np.concatenate([part.maps[0][part.tris, 2:].mean(axis=1) for part in painted])
    source = next(materials.source(p.material) for p in painted
                  if not materials.source(p.material).value(f"layer{bed_layer}_wsm", 1))
    splat = load_rgba(materials._texture(source, ("blendMap",)))
    under = (sample(splat, middle[:, 0], middle[:, 1])[:, bed_layer - 2] > 0.5) & aerial
    area = np.linalg.norm(np.cross(corners[:, 1] - corners[:, 0], corners[:, 2] - corners[:, 0]), axis=1) / 2
    spots, corner = np.unique(np.round(corners[..., [0, 2]].reshape(-1, 2), 2), axis=0, return_inverse=True)
    corner = corner.reshape(-1, 3)

    def pools(chosen):
        """Number of the connected group of `chosen` triangles each triangle is in, -1 if none."""
        a, b = np.concatenate([corner[chosen][:, [0, 1]], corner[chosen][:, [1, 2]]]).T
        _, group = connected_components(coo_matrix((np.ones(len(a)), (a, b)), shape=(len(spots),) * 2), directed=False)
        return np.where(chosen, group[corner[:, 0]], -1)

    low = corners[..., 1].min()
    level = low + LAKE_DEPTH
    beds, wet = pools(corners[..., 1].max(axis=1) < low + 0.02), pools(corners[..., 1].min(axis=1) < level)
    lakes = set()
    for bed in np.unique(beds[beds >= 0]):
        here = beds == bed
        if area[here].sum() >= LAKE_AREA and area[here & under].sum() >= LAKE_PAINTED * area[here].sum():
            lakes.add(wet[here][0])
    chosen = np.isin(wet, list(lakes))
    if not chosen.any():
        return 0
    pos = corners[chosen].reshape(-1, 3).copy()
    depth = np.clip((level - pos[:, 1]) / LAKE_DEPTH, 0, 1)[:, None]
    pos[:, 1] = level
    count = len(pos)
    normal, tangent = np.tile(UP, (count, 1)), np.tile([1.0, 0.0, 0.0], (count, 1))
    uv = pos[:, [0, 2]]
    grid.add("ground", materials.lake(), pos, normal, uv, uv, tangent, np.cross(normal, tangent),
             np.arange(count).reshape(-1, 3), color=1 + (np.array(WATER) / LAKE_SHORE - 1) * depth)
    return len(lakes)


# --------------------------------------------------------------------------- worlds

# Addon authors hide what they keep of the track they started from: its models lose their
# transform (a pile at the origin) or are parked 10 km down.
PARKED_BELOW = -5000.0


def session_layers(erp, code, session):
    """Layer resources of the track's common world and of one session's."""
    worlds = {name.rsplit("/", 1)[-1]: name for name in erp.names("World")}
    layers = []
    for world in (f"{code}_common.wep", f"{code}_{session}.wep"):
        if world not in worlds:
            known = ", ".join(sorted(w[len(code) + 1:-4] for w in worlds))
            raise SystemExit(f"{erp.path.name} has no {world}; sessions: {known}")
        layers += Package(erp.read(worlds[world])).root.get("layers", [])
    return [layer for layer in dict.fromkeys(layers) if layer in erp]


def instances(erp, layers):
    for layer in layers:
        for instance in Package(erp.read(layer)).root.get("instances", []):
            parts = instance.get("overrides", {})
            yield instance, parts, parts.get("WorldObject", {}).get("transform", np.eye(4))


# --------------------------------------------------------------------------- track corridor

def vector(text):
    return [float(v) for v in text.split(",")]


def polyline(points, closed=True):
    """(points without repeats, arc length at each, total length)."""
    keep = np.linalg.norm(points - np.roll(points, 1, axis=0), axis=1) > 0.05
    if not closed:
        keep[0] = True
    points = points[keep]
    steps = np.linalg.norm(np.roll(points, -1, axis=0) - points, axis=1)
    return points, np.concatenate([[0.0], np.cumsum(steps[:-1])]), steps.sum() if closed else steps[:-1].sum()


def low_pass(values, wavelength, step):
    """Loop samples `step` apart without what varies over less than `wavelength` metres."""
    frequency = np.fft.rfftfreq(len(values), step)
    gain = 1 / (1 + (frequency * wavelength) ** 6)
    spectrum = np.fft.rfft(values, axis=0)
    return np.fft.irfft(spectrum * gain.reshape(-1, *[1] * (values.ndim - 1)), len(values), axis=0)


def headings(points, closed=True):
    forward = np.roll(points, -1, axis=0) - np.roll(points, 1, axis=0)
    if not closed:
        forward[0], forward[-1] = points[1] - points[0], points[-1] - points[-2]
    return forward / np.linalg.norm(forward, axis=1, keepdims=True)


def project(points, arc, right, query):
    """(arc position, lateral offset) of each query point on the polyline's nearest vertex frame."""
    delta = query[:, None, [0, 2]] - points[None][:, :, [0, 2]]
    nearest = (delta ** 2).sum(axis=2).argmin(axis=1)
    offset = query - points[nearest]
    return arc[nearest], np.einsum("ij,ij->i", offset, right[nearest])


class Ground:
    """Heights of the physics terrain's drivable triangles (engine space)."""

    def __init__(self, vertices, triangles):
        self.a, self.b, self.c = (vertices[triangles[:, k]] for k in range(3))
        xz = np.stack([self.a, self.b, self.c])[:, :, [0, 2]]
        self.low, self.high = xz.min(axis=0), xz.max(axis=0)

    def height(self, point):
        """Surface Y under the point nearest to its own Y, or None."""
        p = point[[0, 2]]
        near = np.flatnonzero(((self.low <= p) & (p <= self.high)).all(axis=1))
        a, b, c = self.a[near], self.b[near], self.c[near]
        v0, v1, v2 = (b - a)[:, [0, 2]], (c - a)[:, [0, 2]], p - a[:, [0, 2]]
        den = v0[:, 0] * v1[:, 1] - v1[:, 0] * v0[:, 1]
        ok = np.abs(den) > 1e-9
        den = np.where(ok, den, 1.0)
        u = (v2[:, 0] * v1[:, 1] - v1[:, 0] * v2[:, 1]) / den
        v = (v0[:, 0] * v2[:, 1] - v2[:, 0] * v0[:, 1]) / den
        ok &= (u >= -1e-6) & (v >= -1e-6) & (u + v <= 1 + 1e-6)
        if not ok.any():
            return None
        y = (a[:, 1] + u * (b - a)[:, 1] + v * (c - a)[:, 1])[ok]
        return float(y[np.abs(y - point[1]).argmin()])


def frames(points, half_width, ground, closed=True):
    """Points put on the ground, and the right and up vectors of its crossfall."""
    forward = headings(points, closed)
    level = np.cross(UP, forward)
    level /= np.linalg.norm(level, axis=1, keepdims=True)
    points, right = points.copy(), level.copy()
    for i, point in enumerate(points):
        y = ground.height(point)
        if y is not None:
            point[1] = y
        reach = 0.6 * half_width[i]
        sides = [ground.height(point + s * reach * level[i]) for s in (-1.0, 1.0)]
        if None not in sides and abs(sides[1] - sides[0]) < reach:
            right[i, 1] = (sides[1] - sides[0]) / (2 * reach)
    right -= np.einsum("ij,ij->i", right, forward)[:, None] * forward
    right /= np.linalg.norm(right, axis=1, keepdims=True)
    return points, right, np.cross(forward, right)


STATION_STEP = 1.0     # m between the samples the centreline is smoothed on
STATION_STRIDE = 5     # samples per written point
CENTRE_WAVELENGTH = 100.0
PATH_WAVELENGTH = 60.0


def build_track(erp, code, name, ground):
    """FoxTrack corridor in engine space.

    main: the `maintrack` spline (a knot every 5-10 m from the finish line on) moved
    near the middle of the road: the trackspace gates, every ~18 m, hold the road's
    right and left edge (point2, point3) and the outer limits (point1, point4). The
    spline itself runs off-centre. Smoothness matters more than the exact middle: the
    engine lays its racing lines out as offsets from this path and cannot steer its
    kinks out again. pitLane: the `pit_1` spline. lines.fastest: the AI
    spline's gates, which stand on its racing line. The engine probes the real edges;
    the widths are its hints."""
    def bxml(kind, suffix=""):
        resource = next((n for n in erp.names(kind) if n.split("?")[0].endswith(suffix) and f"/{code}/" in n), None)
        if resource is None:
            raise SystemExit(f"{erp.path.name} has no {kind} resource for {code}")
        return read_bxml(erp.read(resource))

    splines = {s.get("name"): np.array([vector(k.get("position")) for k in s]) * TO_ENGINE
               for s in bxml("TrackSpace").iter("TrackSpaceSpline")}
    volumes = next(v for v in bxml("TS").iter("VolumeList") if v.get("type") == "main")
    gates = np.array([[vector(v.find("Gates")[0].get(f"point{k}")) for k in range(1, 5)]
                      for v in volumes.iter("Volume")]) * TO_ENGINE

    knots, arc, length = polyline(splines["maintrack"])
    count = round(length / (STATION_STEP * STATION_STRIDE)) * STATION_STRIDE
    step = length / count
    even = np.arange(count) * step
    knots = low_pass(np.column_stack([np.interp(even, arc, knots[:, k], period=length) for k in range(3)]),
                     PATH_WAVELENGTH, step)
    arc = even
    level = np.cross(UP, headings(knots))
    level /= np.linalg.norm(level, axis=1, keepdims=True)
    s, _ = project(knots, arc, level, gates[:, 1:3].mean(axis=1))
    order = np.argsort(s, kind="stable")
    edges = np.stack([project(knots, arc, level, gates[:, k])[1] for k in range(4)], axis=1)[order]
    outer_r, right_edge, left_edge, outer_l = (np.interp(arc, s[order], edges[:, k], period=length) for k in range(4))
    centre = low_pass((right_edge + left_edge) / 2, CENTRE_WAVELENGTH, step)
    path = low_pass(knots + level * centre[:, None], PATH_WAVELENGTH, step)
    road = np.maximum(np.stack([centre - left_edge, right_edge - centre], axis=1), 2.0)
    points, right, _ = frames(path, road.min(axis=1), ground)
    points[:, 1] = low_pass(points[:, 1], PATH_WAVELENGTH, step)
    points, road = points[::STATION_STRIDE], road[::STATION_STRIDE]
    outer = np.maximum(np.stack([centre - outer_l, outer_r - centre], axis=1)[::STATION_STRIDE], road)
    widths = np.column_stack([road, outer, outer])
    forward = headings(points)
    right = low_pass(right, PATH_WAVELENGTH, step)[::STATION_STRIDE]
    right -= np.einsum("ij,ij->i", right, forward)[:, None] * forward
    right /= np.linalg.norm(right, axis=1, keepdims=True)
    up = np.cross(forward, right)
    points, arc, length = polyline(points)

    ai = bxml("AISplineData")
    links = {link.get("id"): link.get("to_gate") for link in ai.find("links")}
    route = next(r for r in ai.find("routes") if r.get("type") == "track")
    ids = [links[str(i)] for i in range(int(route.get("from_link")), int(route.get("to_link")) + 1)]
    by_id = {g.get("id"): g for g in ai.find("gates")}
    racing = []
    for gate in (by_id[i] for i in ids):
        lateral = next(float(w.get("length")) for w in gate.iter("waypoint") if w.get("type") == "racing_line")
        racing.append([float(gate.find("position").get(k)) + lateral * float(gate.find("normal").get(k))
                       for k in "xyz"])
    line_s, lateral = project(points, arc, right, np.array(racing) * TO_ENGINE)
    line_order = np.argsort(line_s, kind="stable")
    fastest = np.interp(arc, line_s[line_order], lateral[line_order], period=length)

    track = {
        "format": "FoxTrack", "version": 1, "name": name,
        "_notes": [f"Generated by Tools/External/F1/import_f1_track.py from {erp.path.name}: main loop from the finish "
                   "line, smoothed, near the middle of the trackspace gates' road edges; widths [roadL, roadR, "
                   "outerL, outerR, outerL, outerR] are hints, the engine probes the edges; lines.fastest from the "
                   "AI spline."],
        "main": {"points": rows(points, 4), "right": rows(right, 4), "up": rows(up, 4), "widths": rows(widths, 3)},
        "lines": {"fastest": {"lateral": rounded(fastest, 3)}},
    }
    pit_count = 0
    if "pit_1" in splines:
        pit, _, _ = polyline(splines["pit_1"], closed=False)
        pit, pit_right, pit_up = frames(pit, np.full(len(pit), 2.3), ground, closed=False)
        track["pitLane"] = {"points": rows(pit, 4), "right": rows(pit_right, 4), "up": rows(pit_up, 4),
                            "widths": [[2.3, 2.3, 4.0, 4.0, 4.0, 4.0]] * len(pit)}
        pit_count = len(pit)
    return track, points, length, pit_count


# --------------------------------------------------------------------------- main

@dataclass(eq=False)
class FixedModel:
    """A model modelled where it stands: `submeshes` in EGO world space, `binding` their
    materials by slot."""
    name: str
    submeshes: list
    binding: dict
    casts_shadow: bool


@dataclass(eq=False)
class TrackSource:
    """What a layout may change before the track is baked, in EGO world space except for the
    engine-space `track`. `world` holds [instance, parts, matrix] of the models and crowd
    zones, `fixed` the FixedModels (sponsor boards, distant woods), `ground` the GroundParts
    and `keep_spectators` a function of positions, see Crowd.place."""
    erp: object
    materials: MaterialLibrary
    surfaces: SurfaceLibrary
    models: ModelLibrary
    vertices: np.ndarray
    triangles: np.ndarray
    codes: np.ndarray
    track: dict
    world: list
    ground: list
    fixed: list
    keep_spectators: object = None


def addon_files(addon):
    """(track manifest, archive path, external mip directory) of a track addon."""
    for manifest_path in sorted(addon.rglob("manifest.json")):
        archives = sorted(manifest_path.parent.glob("*.erp"))
        if not archives:
            continue
        Erp(archives[0]).file.close()  # a damaged addon fails here, with the reason
        manifest = read_json(manifest_path)
        mipmaps = next((manifest_path.parent / d["source"] for d in manifest.get("copy_directories", [])
                        if "mipmaps" in d["source"]), None)
        return manifest, manifest_path.parent / manifest["erp"], mipmaps
    raise SystemExit(f"{addon} holds no track (a manifest.json next to an .erp)")


def game_files(game, code, session):
    """The same of a track of the base game: its archives read as one."""
    packages = game / "2025_asset_groups/environment_package/tracks"
    paths = [packages / code / f"wep/{code}_common.erp", packages / code / f"wep/{code}_{session}.erp",
             packages / code / f"{code}_common.erp", packages / "common_all_tracks.erp"]
    missing = [str(p) for p in paths if not p.is_file()]
    if missing:
        raise SystemExit(f"no base-game track {code!r}: {', '.join(missing)} not found")
    return {"track_code": code, "track_name": code.replace("_", " ").title()}, ErpSet(paths), None


def write_surfaces(path, codes, source):
    table = {SURFACES[c][0]: SURFACES[c][1] for c in sorted(codes) if SURFACES.get(c)}
    path.write_text(json.dumps({
        "format": "FoxSurfaces", "version": 1,
        "_notes": [f"Generated by {GENERATOR} from the physics material codes of {source}; the values are the other source's "
                   "tracks' matching surfaces."],
        "surfaces": table}, indent=2) + "\n", encoding="ascii", newline="\n")


def add_collision(grid, vertices, triangles, codes):
    """The physics terrain as collision.gltf, one primitive per surface (walls share one)."""
    prims = grid.files.setdefault("collision", ("collision", {}))[1]
    blank = np.zeros((len(vertices), 2))
    up, east = np.tile(UP, (len(vertices), 1)), np.tile([1.0, 0.0, 0.0], (len(vertices), 1))
    names = np.array([SURFACES[c][0] if SURFACES.get(c) else "wall" for c in codes])
    for name in np.unique(names):
        mat = Material(f"collision_{name}")
        mat.surface = None if name == "wall" else str(name)
        prims[mat.name] = Primitive(mat)
        prims[mat.name].add(vertices, up, blank, blank, blank, east, np.cross(up, east), triangles[names == name])
    grid.triangles["collision"] += len(triangles)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("track", type=Path, help="directory of one track addon, or a base-game track code (with --game)")
    ap.add_argument("--out", type=Path, help="default: Assets/Tracks/<Name>")
    ap.add_argument("--scene", type=Path, help="default: Assets/Scenes/<name>.json")
    ap.add_argument("--name", help="default: the manifest's track name")
    ap.add_argument("--game", type=Path, help="F1 25 install directory, for full-size shared textures")
    ap.add_argument("--session", default="f1", help="session world to place besides the common one (default f1)")
    ap.add_argument("--cell-size", type=float, default=250.0)
    ap.add_argument("--max-texture-size", type=int, default=2048)
    ap.add_argument("--instance-from", type=int, default=2, metavar="N",
                    help="instance the models placed at least N times (default 2)")
    ap.add_argument("--track-only", action="store_true", help="only rewrite track.json")
    ap.add_argument("--layout", help="module here that rebuilds part of the track, e.g. zandvoort_plus")
    args = ap.parse_args()
    layout = importlib.import_module(args.layout) if args.layout else None

    if args.track.is_dir():
        try:
            manifest, archive, mipmaps = addon_files(args.track)
        except ValueError as error:
            raise SystemExit(str(error))
        erp = Erp(archive)
    elif args.game:
        manifest, erp, mipmaps = game_files(args.game, args.track.name, args.session)
    else:
        raise SystemExit(f"{args.track} is not a directory; a base-game track needs --game")
    code, name = manifest["track_code"], args.name or (layout.NAME if layout else manifest["track_name"])
    stem = layout.STEM if layout else re.sub(r"[^A-Za-z0-9]", "", name)
    out = args.out or PROJECT_ASSETS / "Tracks" / stem
    scene = args.scene or PROJECT_ASSETS / "Scenes" / f"{layout.SCENE if layout else stem.lower()}.json"

    vertices, triangles, codes = read_physics_terrain(erp.read(erp.names("TRN~")[0]))
    unknown = sorted(set(codes.tolist()) - set(SURFACES))
    if unknown:
        print(f"warning: unknown physics materials {', '.join(unknown)} become walls")
    drivable = np.array([bool(SURFACES.get(c)) for c in codes])
    ground = Ground(vertices * TO_ENGINE, triangles[drivable])
    out.mkdir(parents=True, exist_ok=True)
    track, centre, length, pit_count = build_track(erp, code, name, ground)
    if not layout:
        write_track(out / "track.json", track)
        print(f"Track: {length:.0f} m, {len(centre)} main and {pit_count} pit lane points")
        if args.track_only:
            return

    for stale in [*out.glob("*.gltf"), *out.glob("*.bin"), *out.glob("*.foxmat"), *out.glob("textures/*.dds")]:
        stale.unlink()
    staging = Path(tempfile.mkdtemp(prefix="f1_import_"))
    textures = TextureWriter(out, args.max_texture_size)
    surfaces = SurfaceLibrary(erp, mipmaps, args.game, staging)
    materials = MaterialLibrary(erp, surfaces, textures)
    world = list(instances(erp, session_layers(erp, code, args.session)))
    models = ModelLibrary(erp, Counter(parts["Model"]["model"].split("?")[0] for _, parts, _ in world
                                       if parts.get("Model", {}).get("model")))
    grid, crowd = CellGrid(args.cell_size), Crowd(erp, args.game, textures, FANS.get(code))

    placed, pole, bindings, terrain = Counter(), None, {}, []

    def binding_of(model):
        binding = model.get("mat binding")
        if binding not in bindings:
            bindings[binding] = read_material_binding(erp, binding) if binding in erp else {}
        return bindings[binding]

    for _, parts, _ in world:
        model = parts.get("TerrainModel", {})
        if model.get("model") in erp:
            terrain += read_ground(materials, erp, model["model"], binding_of(model))
            placed["terrain"] += 1
    world = [list(entry) for entry in world if "TerrainModel" not in entry[1]
             and not any(STRAIGHT_MODE_BOARD in name for name in binding_of(entry[1].get("Model", {})).values())]
    fixed = []
    if not args.track.is_dir():  # in an addon they are left-overs, see PARKED_BELOW
        for _, parts, _ in world:
            model, render = parts.get("Model", {}), parts.get("Render", {})
            if (model.get("model") and "transform" not in parts.get("WorldObject", {})
                    and render.get("render to main scene", True)):
                fixed.append(FixedModel(model["model"].split("?")[0].rsplit("/", 1)[-1].removesuffix(".idf"),
                                        models.get(model["model"]), binding_of(model), render.get("cast shadows", True)))
    keep_spectators = None
    if layout:
        source = TrackSource(erp, materials, surfaces, models, vertices, triangles, codes, track, world, terrain, fixed)
        layout.rework(source)
        vertices, triangles, codes, track, world, terrain, fixed, keep_spectators = (
            source.vertices, source.triangles, source.codes, source.track, source.world, source.ground, source.fixed,
            source.keep_spectators)
        drivable = np.array([bool(SURFACES.get(c)) for c in codes])
        ground = Ground(vertices * TO_ENGINE, triangles[drivable])
        centre, _, length = polyline(np.array(track["main"]["points"]))
        write_track(out / "track.json", track)
        print(f"Track: {length:.0f} m, {len(centre)} main and {pit_count} pit lane points")
        if args.track_only:
            return

    for part in terrain:
        place_ground(grid, materials, part)
    placed["lakes"] = place_lakes(grid, materials, terrain)
    for model in fixed:
        place_model(grid, materials, [model.submeshes], model.binding, np.eye(4), model.casts_shadow)
    placed["fixed models"] = len(fixed)

    def drawn_model(parts, matrix):
        model = parts.get("Model", {}).get("model")
        return model if "transform" in parts.get("WorldObject", {}) and matrix[3, 1] >= PARKED_BELOW else None

    copies = Counter(drawn_model(parts, matrix) for _, parts, matrix in world)
    for instance, parts, matrix in world:
        slot = parts.get("VehPlacement", {})
        if slot and instance["name"].endswith("$GridSlot1"):
            pole = matrix[3, :3] * TO_ENGINE
        if "CrowdZone" in parts and matrix[3, 1] > PARKED_BELOW:
            placed["spectators"] += crowd.place(grid, parts["CrowdZone"].get("id", 0), matrix, centre * TO_ENGINE,
                                                keep_spectators)
        model = parts.get("Model")
        if not model or not model.get("model"):
            continue
        if not drawn_model(parts, matrix):
            placed["hidden models"] += 1
            continue
        levels, distances = models.levels(model["model"])
        placed["models" if levels[0] else "missing models"] += 1
        instanced = copies[model["model"]] >= args.instance_from or len(levels) > 1
        place_model(grid, materials, levels, binding_of(model), matrix, parts.get("Render", {}).get("cast shadows", True),
                    model["model"] if instanced else None, distances)
    if pole is None:
        raise SystemExit(f"{erp.path.name} places no GridSlot1")

    add_collision(grid, vertices, triangles, codes)
    write_surfaces(out / "surfaces.json", set(codes.tolist()), erp.path.name)
    entries = []
    for file_stem, (kind, prims) in sorted(grid.files.items()):
        write_gltf(out / f"{file_stem}.gltf", file_stem, list(prims.values()), GENERATOR)
        entries.append((project_path(out / f"{file_stem}.gltf"), kind))
    # One file for the whole track: the engine culls placements, and a draw call per tile costs
    # more than testing the far ones.
    for kind, props in sorted(grid.props.items()):
        used, names = [], Counter()
        for (model, _), (levels, distances, placements, _) in props.items():
            if placements:
                prop = model.split("?")[0].rsplit("/", 1)[-1].removesuffix(".idf")
                names[prop] += 1  # a tree has one entry per variation tint
                used.append((prop + (f"_{names[prop]}" if names[prop] > 1 else ""), levels, distances,
                             list(map(np.array, zip(*placements)))))
        if not used:
            continue
        write_gltf(out / f"{kind}_props.gltf", f"{kind}_props", [], GENERATOR, used)
        entries.append((project_path(out / f"{kind}_props.gltf"), kind))
        for _, levels, _, (translations, _, _) in used:
            counts = [sum(len(i) for prim in level for i in prim.idx) for level in levels]
            grid.triangles[f"{kind} props"] += counts[0]
            grid.triangles[f"{kind} props placed"] += counts[0] * len(translations)
            grid.triangles[f"{kind} props coarser levels"] += sum(counts[1:])
            placed["coarser levels"] += len(levels) - 1
        placed["instanced models"] += len(used)
        placed["instances"] += sum(len(u[3][0]) for u in used)
    materials.write_sidecars(out)
    textures.cleanup()
    shutil.rmtree(staging, ignore_errors=True)

    pole[1] = ground.height(pole) or pole[1]
    nearest = np.linalg.norm(centre - pole, axis=1).argmin()
    direction = headings(centre)[nearest]
    yaw = math.degrees(math.atan2(direction[0], direction[2]))
    low = np.minimum(grid.low, vertices.min(axis=0))
    high = np.maximum(grid.high, vertices.max(axis=0))
    write_scene(scene, name, entries, pole, yaw, np.array([low[0], low[1], -high[2]]),
                np.array([high[0], high[1], -low[2]]), float(vertices[:, 1].min()) - 40.0,
                project_path(out / "surfaces.json"), project_path(out / "track.json"))
    level = json.loads(scene.read_text(encoding="ascii"))
    next(e for e in level["entities"] if e["name"] == "Sun")["components"]["directionalLight"].update(SUN)
    scene.write_text(json.dumps(level, indent=2) + "\n", encoding="ascii", newline="\n")

    print(f"Output: {out}  scene: {scene}")
    print("Triangles: " + ", ".join(f"{k} {v}" for k, v in sorted(grid.triangles.items())))
    print("Placed: " + ", ".join(f"{k} {v}" for k, v in sorted(placed.items())))
    print(f"  {len(entries)} meshes, {len(materials.cache)} materials, {len(textures.written)} textures")
    print(f"  pole {rounded(pole, 3)} yaw {yaw:.2f}")
    if surfaces.low_res:
        print(f"  {len(surfaces.low_res)} base-game textures at their inline size"
              + ("" if args.game else " (pass --game with an F1 25 install for full size)"))
    if materials.missing:
        print(f"  {len(materials.missing)} materials not in the archive")


if __name__ == "__main__":
    main()
