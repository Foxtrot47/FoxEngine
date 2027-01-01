"""Spectators of an F1 25 track: the track places them, the game's crowd package has the people.

The track's CrowdPlacement lists every spectator's position and yaw by zone; CrowdZone
instances of the world place the zones. The game's crowd package draws distant people as
sprites: per model a texture array of eight views (45 degrees apart, front first) in
neutral grey, a mask (red top, green bottom, blue shoes, red+green skin) and palettes the
clothes take their colours from. Here a fixed number of random looks is baked into one
atlas and each spectator becomes a cylindrical billboard with the view the track sees.
"""

import io
import math

import numpy as np
from PIL import Image
from scipy.ndimage import distance_transform_edt

from ego_assets import SURFACE_FORMATS, Erp, EgoMaterial, Package, dds_header, read_bxml, read_mesh
from lmu_assets import Material, linear_to_srgb, srgb_to_linear

CONFIG = "2025_asset_groups/crowd_package/hot/config/config.erp"
CELL = (32, 64)            # one view of a sprite, px
ATLAS = (1024, 1024)
VIEWS = (-1, 0, 1)         # views kept per look; people face the track
SPECTATOR_ZONES = 2_000_000  # zone ids from here on are marshals and podium guests
GREY = 0.2159              # linear value of the sprites' neutral cloth
SOLID = 0.9                # alpha from which a sprite's texel is free of its background


def cut_out(picture):
    """The sprite without its background, whose colour (often white) and faint alpha reach
    into the outline: transparent there, and soft texels take the nearest solid one's colour."""
    alpha = picture[..., 3]
    background = np.median(alpha[alpha < 0.5]) if (alpha < 0.5).any() else 0.0
    alpha = np.clip((alpha - background) / (1 - background), 0, 1)
    rgb = picture[..., :3].copy()
    size = CELL[1]
    for top in range(0, len(alpha), size):  # the views are stacked: none may borrow from the next
        view = slice(top, top + size)
        solid = alpha[view] >= SOLID
        if solid.any():
            row, column = distance_transform_edt(~solid, return_distances=False, return_indices=True)
            rgb[view] = rgb[view][row, column]
    return np.dstack([rgb, alpha])


class Crowd:
    def __init__(self, erp, game, textures, fans=None, seed=1):
        """`fans`: (share, sRGB colours) of the spectators who wear a team's colours."""
        self.random, self.fans = np.random.default_rng(seed), fans
        self.zones = self._zones(erp)
        self.material, self.looks = None, {}
        config = game / CONFIG if game else None
        if self.zones and config and config.is_file():
            self._bake(Erp(config), textures)

    @staticmethod
    def _zones(erp):
        names = erp.names("CrowdPlacement")
        if not names:
            return {}
        return {zone["id"]: zone["members"] for zone in Package(erp.read(names[0])).root["zones"]
                if zone["id"] < SPECTATOR_ZONES and zone["members"]}

    # ---- looks

    @staticmethod
    def _slices(erp, name):
        """RGBA images of a texture array."""
        name += "" if name.endswith(".image") else ".image"
        _, _, fmt, width, height, _, _, slices, _, _ = np.frombuffer(erp.read(name, 0)[:40], "<u4").tolist()
        dxgi, block = SURFACE_FORMATS[fmt]
        data = erp.read(name, 1)
        size = len(data) // slices
        images = []
        for i in range(slices):
            image = Image.open(io.BytesIO(dds_header(width, height, 1, dxgi, block) + data[i * size:(i + 1) * size]))
            images.append(np.asarray(image.convert("RGBA")).astype(np.float64) / 255)
        return images

    def _bake(self, erp, textures):
        palettes = {group.get("name"): [[float(v) for v in colour.get("rgb").split(",")] for colour in group]
                    for group in read_bxml(erp.read(erp.names("CrowdPalette")[0]))}
        columns, rows = ATLAS[0] // CELL[0], ATLAS[1] // CELL[1]
        count = columns * rows // len(VIEWS)
        atlas = np.zeros((ATLAS[1], ATLAS[0], 4))
        cell = 0
        config = read_bxml(erp.read(erp.names("CrowdConfig")[0]))
        for group in config.iter("set"):
            share = float(group.get("frequency")) / 100
            models = [m for m in group.iter("model") if float(m.get("frequency")) > 0]
            if share <= 0 or not models:
                continue
            weight = np.array([float(m.get("frequency")) for m in models])
            sprites, looks = {}, []
            for _ in range(int(count * share)):
                pick = int(self.random.choice(len(models), p=weight / weight.sum()))
                if pick not in sprites:
                    sprites[pick] = self._sprite(erp, models[pick])
                pictures, masks, card = sprites[pick]
                variants = list(models[pick].iter("variant"))
                palette = variants[self.random.integers(len(variants))].find("palette")
                colours = [self._colour(palettes.get(palette.get(c))) for c in ("red", "green", "blue")]
                if self.fans and self.random.random() < self.fans[0]:
                    colours[0] = self._colour(self.fans[1])
                slice_ = int(self.random.integers(len(pictures)))
                rgba = cut_out(self._dress(pictures[slice_], masks[slice_ % len(masks)], colours))
                views = len(rgba) // CELL[1]
                origins = []
                for view in VIEWS:
                    x, y = cell % columns * CELL[0], cell // columns * CELL[1]
                    top = view % views * CELL[1]
                    atlas[y:y + CELL[1], x:x + CELL[0]] = rgba[top:top + CELL[1]]
                    origins.append((x / ATLAS[0], y / ATLAS[1]))
                    cell += 1
                looks.append((card, origins))
            scale = float(group.get("min_scale")), float(group.get("max_scale"))
            self.looks[group.get("name")] = (share, scale, looks)
        mat = Material("crowd")
        mat.alpha_mode, mat.alpha_cutoff, mat.billboard = "MASK", 0.4, "cylindrical"
        mat.base_color = textures.encode("crowd_atlas.dds", atlas, cutoff=mat.alpha_cutoff)
        mat.metal_rough = textures.solid("solid_mr_e600.dds", [255, 230, 0, 255])
        self.material = mat

    def _colour(self, palette):
        rgb = palette[self.random.integers(len(palette))] if palette else (0.5, 0.5, 0.5)
        return srgb_to_linear(np.array(rgb, np.float64))

    def _sprite(self, erp, model):
        """(views, masks, (half width, height)) of a model's billboard."""
        billboard = model.find("billboard")
        stem = billboard.get("name").split("?")[0]
        name = next(n for n in erp.names("GfxMaterialRes")
                    if n.endswith("/crowd_billboard.material") and n.split("/")[-3] == stem.split("/")[-3])
        source = EgoMaterial(erp, name)
        card = read_mesh(erp, f"{stem}?lod=0&mesh")[0].streams["texcoord", 0]
        return (self._slices(erp, source.textures["diffuseTex"]), self._slices(erp, source.textures["tintTex"]),
                (float(card[:, 0].max()), float(card[:, 1].max())))

    @staticmethod
    def _dress(picture, mask, colours):
        out = picture.copy()
        red, green, blue = (mask[..., k] > 0.5 for k in range(3))
        parts = (red & ~green & ~blue, green & ~red & ~blue, blue & ~red & ~green)
        linear = srgb_to_linear(picture[..., :3])
        for part, colour in zip(parts, colours):
            linear[part] *= np.asarray(colour) / GREY
        out[..., :3] = linear_to_srgb(np.clip(linear, 0, 1))
        return out

    # ---- placement

    def place(self, grid, zone, matrix, track, keep=None):
        """Adds a CrowdZone's spectators; `track` is the centreline in EGO space;
        `keep(positions)` returns the positions to use, how far each turned (radians) and a mask."""
        members = self.zones.get(zone, [])
        if self.material is None or not members:
            return 0
        position = np.array([m["position"][:3] for m in members]) @ matrix[:3, :3] + matrix[3, :3]
        turned = 0.0
        if keep is not None:
            position, turned, kept = keep(position)
            members, position, turned = [m for m, k in zip(members, kept) if k], position[kept], turned[kept]
            if not members:
                return 0
        turn = np.array([m["orientation"] for m in members])
        yaw = 2 * np.arctan2(turn[:, 1], turn[:, 3]) + math.atan2(matrix[2, 0], matrix[2, 2]) + turned
        middle = position.mean(axis=0)
        near = track[np.linalg.norm(track[:, [0, 2]] - middle[[0, 2]], axis=1).argmin()]
        away = near - position
        seen = (np.arctan2(away[:, 0], away[:, 2]) - yaw + math.pi) % (2 * math.pi) - math.pi
        view = np.clip(np.rint(seen / (math.pi / 4)), VIEWS[0], VIEWS[-1]).astype(int) - VIEWS[0]
        names = list(self.looks)
        shares = np.array([self.looks[n][0] for n in names])
        count = len(members)
        offsets, uv = np.zeros((count, 4, 2)), np.zeros((count, 4, 2))
        for i, member in enumerate(members):
            wanted = member.get("set", b"").rstrip(b"\0").decode("latin-1")
            name = wanted if wanted in self.looks else names[self.random.choice(len(names), p=shares / shares.sum())]
            _, scale, looks = self.looks[name]
            (half, height), origins = looks[self.random.integers(len(looks))]
            size = self.random.uniform(*scale)
            u, v = origins[view[i]]
            du, dv = CELL[0] / ATLAS[0], CELL[1] / ATLAS[1]
            offsets[i] = np.array([[-half, height], [-half, 0], [half, height], [half, 0]]) * size
            uv[i] = [[u, v], [u, v + dv], [u + du, v], [u + du, v + dv]]
        total = count * 4
        pos = np.repeat(position, 4, axis=0)
        normal = np.tile([0.0, 1.0, 0.0], (total, 1))
        tangent = np.tile([1.0, 0.0, 0.0], (total, 1))
        tris = (np.array([[0, 1, 2], [3, 2, 1]])[None] + 4 * np.arange(count)[:, None, None]).reshape(-1, 3)
        uv = uv.reshape(-1, 2)
        grid.add("crowd", self.material, pos, normal, uv, uv, tangent, np.cross(normal, tangent), tris,
                 offsets.reshape(-1, 2))
        return count
