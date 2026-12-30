"""Zandvoort+: Zandvoort with more places to pass (import_f1_track.py --layout zandvoort_plus).

Turns 11 to 13 are a new road: a heavy left stop (r22), an open right (r40), 120 m flat out
and a slower right (r38) into the old run to the banked last corner. Tarzan's braking zone
is wider and its apex later, Hugenholtz's exit is wider. The rest is the game's track.

`old` is the game's centreline, `new` the line of the rebuilt part: it starts LEAD metres
before the road leaves the old one (A) and ends LEAD metres after it is back (B). Offsets
along it are metres right of the line."""

import math
import re
from dataclasses import replace

import numpy as np
import shapely
from scipy.ndimage import distance_transform_edt, gaussian_filter, gaussian_filter1d, maximum_filter1d
from scipy.spatial import cKDTree
from shapely.geometry import LineString, Polygon
from shapely.ops import polygonize, unary_union

from lmu_assets import load_rgba
from rework import (GroundMap, Heights, Path, Relief, blend_heights, chain, curve, filleted, plan, quilt, smoothstep,
                    strip, triangulate, turned, value_noise, weld, world, write_bc7, zipper)

NAME, STEM, SCENE = "Zandvoort+", "ZandvoortPlus", "zandvoort_plus"

# github.com/bacinger/f1-circuits nl-1948, metres east and north of (4.5387, 52.3843), to
# plan coordinates: least squares over the unchanged part, 1.74 m RMS.
TURN, SHIFT = 0.02190521018729215, np.array([-467.4851501002879, -431.4041380134145])


def geo(x, y):
    c, s = math.cos(TURN), math.sin(TURN)
    return np.array([c * x - s * y, s * x + c * y]) + SHIFT


CORNERS = [geo(200, 239), geo(275, 205), geo(270, 7)]
RADII, BLENDS = [22.0, 40.0, 38.0], [12.0, 13.0, 16.0]
LEAVE, REJOIN = 3060.0, 3604.0     # arc positions of A and B on the old line
LEAD = 60.0
ELEVATION = {60: 3.5, 100: 3.4, 150: 3.15, 200: 2.55, 240: 2.45, 290: 2.75, 340: 2.9, 400: 3.05, 450: 3.2, 500: 3.05,
             552: 3.1}             # metres, at arc positions of the new line
UV = 1 / 32                        # the road's UV per metre, both ways
MACRO = 1 / 1280                   # the splat and macro maps' UV per metre

BASE = re.compile(r"zan_(track_[ab]|offtrack_[ab]|bm_track_[ab]|bm_terrain_a)$")
KERB = re.compile(r"zan_(kerb|rumble)_")


def short(part):
    return part.material.rsplit("/", 1)[-1].rsplit(".", 1)[0]


class Row:
    """A row of road vertices across the track, left to right."""

    def __init__(self, vertices, start, right):
        self.start, self.right = start, right
        self.pos = np.array([part.pos[k] for part, k in vertices])
        self.normal = np.array([part.normal[k, :3] for part, k in vertices])
        self.uv = np.array([part.maps[0][k, :2] for part, k in vertices])
        self.parts = [part for part, _ in vertices]


def covered(xy, part, box):
    """Mask of plan points (a regular grid's, row by row) a part's triangles cover."""
    tris = plan(part.pos)[part.tris]
    middle = tris.mean(axis=1)
    near = ((middle > [box[0], box[1]]) & (middle < [box[2], box[3]])).all(axis=1)
    if not near.any():
        return np.zeros(len(xy), bool)
    shape = shapely.union_all(shapely.polygons(tris[near]), grid_size=1e-3)
    shapely.prepare(shape)
    return shapely.contains_xy(shape, xy[:, 0], xy[:, 1])


class Layout:
    def __init__(self, source):
        self.source = source
        self.old = Path(np.array(source.track["main"]["points"])[:, [0, 2]], closed=True)
        self.parts = {}
        for part in source.ground:
            self.parts.setdefault(short(part), []).append(part)
        self.old_parts = {name: [replace(p) for p in parts] for name, parts in self.parts.items()}
        self.joints = []
        self._line()
        self._old_edges()
        self.relief = Relief([p for name, parts in self.old_parts.items() if BASE.match(name) for p in parts])

    # ---- the line

    def _line(self):
        old = self.old
        a, ahead, _ = old.frame(LEAVE)
        b, back, _ = old.frame(REJOIN)
        first, last = a + 14.5 * ahead, b - 14.5 * back

        def bend(before, at, after):
            u, v = at - before, after - at
            turn = abs(math.atan2(u[0] * v[1] - u[1] * v[0], u @ v))
            blend = 9.0
            return (14 - blend / 2) / math.tan(turn / 2), blend

        r0, b0 = bend(a, first, CORNERS[0])
        r1, b1 = bend(CORNERS[2], last, b)
        points = filleted([a, first, *CORNERS, last, b], [r0, *RADII, r1], [b0, *BLENDS, b1])
        self.spine = Path(points, 0.25)
        lead = np.arange(LEAD, 0, -0.25)
        before = old.frame(LEAVE - lead)[0]
        after = old.frame(REJOIN + lead[::-1])[0]
        self.new = Path(np.vstack([before, self.spine.xy, after]), 0.25)
        self.a = self.new.project(a[None])[0][0]
        self.b = self.new.project(b[None])[0][0]

        # Road edges and armco lines, metres from the line at arc positions n of `new`.
        self.edge = {1: curve({60: 7.0, 80: 7.2, 120: 7.8, 175: 8.0, 205: 7.4, 240: 6.6, 270: 6.6, 300: 5.9, 390: 5.9,
                               425: 6.9, 460: 6.9, 490: 6.3, 551: 5.6}),
                     -1: curve({60: 7.0, 80: 7.0, 120: 7.0, 175: 7.0, 205: 7.0, 240: 6.6, 270: 6.6, 300: 5.9, 390: 5.9,
                                425: 6.9, 460: 6.9, 490: 6.3, 551: 5.0})}
        self.armco = {1: curve({70: 9.3, 90: 11.5, 130: 14, 155: 17.5, 170: 23, 183: 32, 195: 37, 210: 36, 222: 25,
                                234: 14.5, 248: 12.5, 270: 12.5, 300: 12.6, 400: 12.8, 440: 14.5, 470: 15.5, 495: 14.5,
                                511: 12.07}),
                      -1: curve({78: 10.62, 92: 10.5, 130: 10.4, 165: 10.6, 185: 11.5, 215: 12.5, 240: 13.5, 275: 13.5,
                                 300: 12.6, 385: 12.6, 410: 13.5, 430: 17, 445: 21.5, 460: 24.8, 475: 26.15})}
        # Width of the reshaped ground behind the armco.
        self.bank = {1: curve({60: 1.5, 90: 3, 150: 6, 230: 6, 300: 6, 500: 5, 551: 2}),
                     -1: curve({60: 1.0, 92: 1.5, 150: 2.2, 172: 6, 235: 6, 262: 9, 290: 13, 395: 13, 420: 17, 450: 16,
                                470: 7, 490: 3, 551: 3})}
        # Level ground kept behind it, for the fences.
        self.ledge = {1: curve({60: 1.0, 551: 1.0}), -1: curve({250: 1.0, 285: 4.8, 455: 4.8, 475: 1.0})}
        # Steepest ground between the road and the armco.
        self.rise = {1: curve({60: 0.06, 160: 0.07, 230: 0.07, 551: 0.06}),
                     -1: curve({60: 0.06, 400: 0.07, 440: 0.2, 475: 0.3, 551: 0.3})}
        # Crossfall, rise per metre to the right: into every corner.
        self.camber = curve({110: 0.012, 185: 0.03, 215: 0.03, 250: -0.025, 280: -0.025, 315: -0.01, 385: -0.015,
                             430: -0.055, 475: -0.06, 515: -0.075, 551: -0.1})

    # ---- where the old track is cut

    def _row(self, s, keep):
        """The edge the road is left with when it is cut across at the old line's `s` and the
        triangles on side `keep` (-1 before, 1 past it) stay."""
        start, _, right = self.old.frame(s)
        forward = np.array([-right[1], right[0]])
        corners = []
        for name in ("zan_track_a", "zan_track_b"):
            for part in self.parts[name]:
                at, lateral = self.old.project(plan(part.pos[part.tris].mean(axis=1)))
                stay = (np.abs(at - s) < 12) & (np.abs(lateral) < 20)
                stay &= (plan(part.pos[part.tris].mean(axis=1)) - start) @ forward * keep > 0
                corners += [(part, k) for k in part.tris[stay].reshape(-1)]
        pos = np.array([part.pos[k] for part, k in corners])
        points, index = weld(pos)
        owner = {i: corners[j] for j, i in enumerate(index)}
        tris = index.reshape(-1, 3)
        edges = np.sort(np.concatenate([tris[:, [0, 1]], tris[:, [1, 2]], tris[:, [2, 0]]]), axis=1)
        edges, count = np.unique(edges, axis=0, return_counts=True)
        edges = edges[count == 1]
        middle = (plan(points[edges].mean(axis=1)) - start) @ forward
        links = {}
        for p, q in edges[np.abs(middle) < 1.5]:
            links.setdefault(p, set()).add(q)
            links.setdefault(q, set()).add(p)
        across = (plan(points) - start) @ right
        at = min(links, key=lambda k: across[k])
        path = [at]
        while True:
            onward = [k for k in links[path[-1]] if k not in path]
            if not onward:
                break
            path.append(max(onward, key=lambda k: across[k]))
        # Drop what follows the road's sides instead of crossing it.
        while len(path) > 2 and across[path[1]] - across[path[0]] < 0.5:
            path.pop(0)
        while len(path) > 2 and across[path[-1]] - across[path[-2]] < 0.5:
            path.pop()
        return Row([owner[k] for k in path], start, right)

    def _side(self, row, xy):
        """Metres past a cut row in driving direction."""
        return (xy - row.start) @ np.array([-row.right[1], row.right[0]])

    def cut(self):
        self.row_a, self.row_b = self._row(LEAVE, -1), self._row(REJOIN, 1)
        n = np.arange(self.a, self.b + 0.1, 1.0)
        sides = [self.new.offset(n, sign * (self.armco[sign](n) + self.bank[sign](n))) for sign in (1, -1)]
        corridor = Polygon(np.vstack([sides[0], sides[1][::-1]])).buffer(0)
        s = np.arange(LEAVE, REJOIN + 0.1, 1.0)
        ring = Polygon(np.vstack([self.old.frame(s)[0], self.spine.xy[::-4]])).buffer(0)
        self.region = unary_union([corridor, LineString(self.spine.xy).buffer(9), ring]).buffer(0)
        if self.region.geom_type != "Polygon":
            self.region = max(self.region.geoms, key=lambda g: g.area)
        shapely.prepare(self.region)
        self.ground_reach = self.region.buffer(12)
        shapely.prepare(self.ground_reach)

    def between(self, xy):
        """Past the cut row at A and not past the one at B, for points near the track there."""
        s, lateral = self.old.project(xy)
        near = np.abs(lateral) < 32
        at_a = near & (np.abs(s - LEAVE) < 40)
        at_b = near & (np.abs(s - REJOIN) < 40)
        inside = (s > LEAVE) & (s < REJOIN)
        inside[at_a] = self._side(self.row_a, xy[at_a]) > 0
        inside[at_b] = self._side(self.row_b, xy[at_b]) < 0
        return inside, at_a | at_b

    def changed(self, xy, verge=0.0):
        """True for points whose ground is rebuilt, and for those within `verge` metres of
        the old line that is gone."""
        inside, joint = self.between(xy)
        out = shapely.contains_xy(self.region, xy[:, 0], xy[:, 1])
        out[joint] &= inside[joint]
        if verge:
            s, lateral = self.old.project(xy)
            out |= inside & (np.abs(lateral) < verge) & (s > LEAVE - 5) & (s < REJOIN + 5)
        return out

    # ---- heights

    def shape_ground(self):
        x0, y0, x1, y1 = self.region.bounds
        frame = (math.floor(x0) - 45, math.floor(y0) - 45, math.ceil(x1) + 45, math.ceil(y1) + 45)
        self.before = Heights(frame)
        for name, parts in self.parts.items():
            if BASE.match(name):
                for part in parts:
                    self.before.add(part.pos, part.tris)
        self.before.fill()
        self.after = Heights(frame)
        self.after.grid = self.before.grid.copy()

        n = np.arange(0, self.new.length + 0.5, 0.5)
        natural = self.before.at(self.new.frame(n)[0])
        planned = curve({**ELEVATION, 0: natural[0], self.new.length: natural[-1]})(n)
        planned = gaussian_filter1d(planned, 24, mode="nearest")
        weight = smoothstep(n, self.a, self.a + 40) * smoothstep(self.b - n, 0, 40)
        level = gaussian_filter1d(natural, 5, mode="nearest")
        level += (planned - level) * weight
        self.level = lambda x: np.interp(x, n, level)

        # At the cuts the crossfall is that of the row, read across the road.
        def row_fall(row):
            _, lateral = self.new.project(plan(row.pos))
            return np.polyfit(lateral, row.pos[:, 1], 1)[0]
        falls = row_fall(self.row_a), row_fall(self.row_b)
        wa, wb = 1 - smoothstep(n, self.a, self.a + 40), 1 - smoothstep(self.b - n, 0, 40)
        fall = self.camber(n) * (1 - wa) * (1 - wb) + falls[0] * wa + falls[1] * wb
        self.fall = lambda x: np.interp(x, n, fall)

        # Between road and armco the ground follows the land as far as `rise` allows.
        self.grade = {}
        for sign in (1, -1):
            edge, wall = self.edge[sign](n), self.armco[sign](n) + self.ledge[sign](n)
            at_edge = level + sign * fall * edge
            wanted = (self.before.at(self.new.offset(n, sign * wall)) - at_edge) / (wall - edge)
            wanted = gaussian_filter1d(np.clip(wanted, -0.05, self.rise[sign](n)), 16, mode="nearest")
            self.grade[sign] = lambda x, v=wanted: np.interp(x, n, v)

        # At the cuts the cross-section is the old ground's own, and fades into the planned one.
        across = np.arange(-32, 32.1, 0.25)
        self.joints = []
        for at in (self.a, self.b):
            here = np.full(len(across), at)
            self.joints.append((at, across, self.before.at(self.new.offset(here, across)) - self.profile(here, across)))

        cells = self.after.points()
        flat = cells.reshape(-1, 2)
        free = shapely.contains_xy(self.region, flat[:, 0], flat[:, 1])
        inside, _ = self.between(flat)
        _, lateral = self.old.project(flat)
        free |= inside & (np.abs(lateral) < 14)
        index = np.flatnonzero(free)
        along, across = self.new.project(flat[index])
        fixed = np.full(len(flat), np.nan)
        reach = np.where(across > 0, self.armco[1](along) + self.ledge[1](along),
                         self.armco[-1](along) + self.ledge[-1](along))
        on = (along >= self.a - 1) & (along <= self.b + 1) & (np.abs(across) <= reach) & inside[index]
        fixed[index[on]] = self.profile(along[on], across[on])
        blend_heights(self.after, fixed.reshape(self.after.shape), free.reshape(self.after.shape))

    def profile(self, n, lateral):
        """Height of the new road and of the ground up to the armco."""
        sign = np.where(lateral > 0, 1, -1)
        edge = np.where(sign > 0, self.edge[1](n), self.edge[-1](n))
        grade = np.where(sign > 0, self.grade[1](n), self.grade[-1](n))
        beyond = np.maximum(np.abs(lateral) - edge, 0.0)
        fall = self.fall(n)
        road = self.level(n) + fall * sign * np.minimum(np.abs(lateral), edge)
        # The verge leaves the road at its crossfall and turns to the ground's grade by 6 m out.
        start = sign * fall
        turn = np.minimum(beyond, 6.0)
        out = road + start * turn + (grade - start) * turn ** 2 / 12 + grade * (beyond - turn)
        for at, across, difference in self.joints:
            out = out + np.interp(lateral, across, difference) * (1 - smoothstep(np.abs(n - at), 0.5, 32.0))
        return out

    def height(self, xy):
        """Height of the finished surface: exact on the new road, else the ground's grid."""
        n, lateral = self.new.project(xy)
        out = self.after.at(xy)
        reach = np.where(lateral > 0, self.armco[1](n) + self.ledge[1](n), self.armco[-1](n) + self.ledge[-1](n)) - 0.6
        on = (n > self.a) & (n < self.b) & (np.abs(lateral) < reach)
        on[on] &= self.changed(xy[on])
        out[on] = self.profile(n[on], lateral[on])
        return out

    # ---- road and ground meshes

    def macro_uv(self, xy):
        return np.column_stack([xy[:, 0], -xy[:, 1]]) * MACRO + 0.5

    def new_part(self, like, xy, y, normal, uv, tris, second=None):
        """A GroundPart in the material of `like`, with maps laid out as its own."""
        first = np.column_stack([uv, self.macro_uv(xy)])
        maps = [first]
        if len(like.maps) > 1:
            maps.append(np.zeros((len(xy), like.maps[1].shape[1])))
            maps[1][:, :2] = uv if second is None else second
            if maps[1].shape[1] > 2:
                maps[1][:, 2:] = [0.0, 1.0]
        weights = None
        if like.weights is not None:
            weights = np.tile(like.weights[np.unique(like.tris)].mean(axis=0), (len(xy), 1))
        return replace(like, pos=world(xy, y), normal=np.column_stack([normal, np.zeros(len(xy))]),
                       tangent=np.tile([1.0, 0.0, 0.0, 1.0], (len(xy), 1)), maps=maps, weights=weights, tris=tris)

    def road_normal(self, n, lateral):
        slope = (self.level(n + 1) - self.level(n - 1)) / 2
        _, forward, right = self.new.frame(n)
        gradient = right * self.fall(n)[:, None] + forward * slope[:, None]
        up = np.column_stack([-gradient[:, 0], np.ones(len(gradient)), gradient[:, 1]])
        return up / np.linalg.norm(up, axis=1, keepdims=True)

    def build_road(self):
        """The new ribbon from cut row to cut row, in the corner material."""
        row_a, row_b = self.row_a, self.row_b
        like = next(p for p in row_b.parts if short(p) == "zan_track_b")
        n = np.arange(math.ceil(self.a + 1.8), self.b - 1.8, 1.0)
        columns = np.linspace(0, 1, 11)
        left, right = -self.edge[-1](n), self.edge[1](n)
        lateral = left[:, None] + (right - left)[:, None] * columns

        def row_info(row):
            _, across = self.new.project(plan(row.pos))
            return across, float(np.median(row.uv[:, 0] - across * UV)), float(np.median(row.uv[:, 1]))
        across_a, u_a, v_a = row_info(row_a)
        across_b, u_b, v_b = row_info(row_b)
        # Ends of the ribbon run out from the cut rows' own edges.
        for across, w in ((across_a, 1 - smoothstep(n, self.a, self.a + 22)),
                          (across_b, 1 - smoothstep(self.b - n, 0, 22))):
            ends = across[0] + (across[-1] - across[0]) * columns
            lateral += (ends - lateral) * w[:, None]
        self.ribbon_n, self.ribbon_edges = n, lateral[:, [0, -1]]
        rows = np.broadcast_to(n[:, None], lateral.shape)
        xy = self.new.offset(rows.ravel(), lateral.ravel())
        along = (rows.ravel() - self.a) / (self.b - self.a)
        turns = round(v_a - (self.b - self.a) * UV - v_b)
        v = v_a + (v_b + turns - v_a) * along
        u = lateral.ravel() * UV + u_a + (u_b - u_a) * smoothstep(along)
        y = self.profile(rows.ravel(), lateral.ravel())
        normal = self.road_normal(rows.ravel(), lateral.ravel())

        tris = [strip(len(n), len(columns))]
        xy, y, uv, normal = [xy], [y], [np.column_stack([u, v])], [normal]
        count = len(xy[0])
        for row, across, first in ((row_a, across_a, True), (row_b, across_b, False)):
            ids = np.arange(count, count + len(row.pos))
            count += len(ids)
            xy.append(plan(row.pos))
            y.append(row.pos[:, 1])
            normal.append(row.normal)
            if first:
                uv.append(np.column_stack([across * UV + u_a, np.full(len(ids), v_a)]))
                tris.append(zipper(ids, np.arange(len(columns)), across, lateral[0]))
            else:
                uv.append(np.column_stack([across * UV + u_b, np.full(len(ids), v_b + turns)]))
                tris.append(zipper(np.arange(len(columns)) + (len(n) - 1) * len(columns), ids, lateral[-1], across))
        xy, y, uv, normal, tris = (np.concatenate(x) for x in (xy, y, uv, normal, tris))
        used = np.unique(like.tris)
        second = uv + np.median(like.maps[1][used, :2] - like.maps[0][used, :2], axis=0)
        self.road = self.new_part(like, xy, y, normal, uv, tris, second=second)
        # Its outline, for the ground mesh to meet.
        grid = np.arange(len(n) * len(columns)).reshape(len(n), -1)
        a_ids = np.arange(grid.size, grid.size + len(row_a.pos))
        b_ids = np.arange(a_ids[-1] + 1, a_ids[-1] + 1 + len(row_b.pos))
        self.road_sides = [np.concatenate([[a_ids[k]], grid[:, k], [b_ids[k]]]) for k in (0, -1)]
        self.road_outline = np.concatenate([a_ids, grid[:, -1], b_ids[::-1], grid[::-1, 0]])
        self.source.ground.append(self.road)

    def open_hole(self, surfaces):
        """(polygon, masks): the ground to rebuild, and which triangles of each
        (pos, tris, verge) surface it replaces. Surfaces overlap - dunes run on under the
        verges - so the hole is the union of all that goes, without islands."""
        middles = [plan(pos[tris].mean(axis=1)) for pos, tris, _ in surfaces]
        masks = [self.changed(m, verge) for m, (_, _, verge) in zip(middles, surfaces)]
        triangles = [shapely.polygons(plan(pos[tris[m]])) for (pos, tris, _), m in zip(surfaces, masks)]
        union = shapely.union_all(shapely.make_valid(np.concatenate(triangles)), grid_size=1e-4)
        union = max(getattr(union, "geoms", [union]), key=lambda g: g.area)
        hole = Polygon(union.exterior)
        masks = [m | shapely.contains_xy(hole, p[:, 0], p[:, 1]) for m, p in zip(masks, middles)]
        return hole, masks

    def spacing(self, xy):
        n, lateral = self.new.project(xy)
        edge = np.where(lateral > 0, self.edge[1](n), self.edge[-1](n))
        gap = np.where((n > self.a) & (n < self.b), np.abs(lateral) - edge, 30.0)
        return np.where(gap < 16, 1.0, 2.0)

    def border_heights(self, points, border):
        """Heights of new ground points: vertices of the old ground keep theirs."""
        distance, nearest = cKDTree(plan(border)).query(points)
        exact = distance < 2e-3
        y = self.height(points)
        y[exact] = border[nearest[exact], 1]
        return y

    def build_ground(self):
        owners = [part for name, parts in self.parts.items() if BASE.match(name) for part in parts]
        lone = "zan_offtrack_a", "zan_bm_terrain_a"  # not part of the track: cut only where the new one needs it
        hole, masks = self.open_hole([(p.pos, p.tris, 0.0 if short(p) in lone else 60.0) for p in owners])
        self.ground_hole = hole
        kept_pos = np.concatenate([o.pos[o.tris[~m]].reshape(-1, 3) for o, m in zip(owners, masks)])
        kept_normal = np.concatenate([o.normal[o.tris[~m]].reshape(-1, 4)[:, :3] for o, m in zip(owners, masks)])
        near = shapely.dwithin(hole.exterior, shapely.points(plan(kept_pos)), 0.01)
        gone = np.concatenate([o.pos[o.tris[m]].reshape(-1, 3) for o, m in zip(owners, masks)])
        edge = shapely.dwithin(hole.exterior, shapely.points(plan(gone)), 0.01)
        border = np.concatenate([kept_pos[near], gone[edge]])
        road = plan(self.road.pos)[self.road_outline]
        road_polygon = Polygon(road)
        sides = [LineString(np.round(plan(self.road.pos)[k], 4)) for k in self.road_sides]
        inside = road_polygon.buffer(-0.05)
        faces = [f for f in polygonize(shapely.union_all([hole.exterior, *sides], grid_size=1e-4))
                 if not inside.contains(f.representative_point()) and f.area > 0.01]
        kept = cKDTree(kept_pos)
        ribbon = cKDTree(road)
        zones = ("zan_bm_track_a", "zan_bm_track_b", "zan_offtrack_a")
        chunks = {name: [] for name in zones}
        for face in faces:
            points, tris, splits = triangulate(face, self.spacing, self.guides())
            y = self.border_heights(points, border)
            normal = self.after.normals(points)
            distance, nearest = kept.query(world(points, y))
            same = distance < 5e-3
            normal[same] = kept_normal[nearest[same]]
            distance, nearest = ribbon.query(points)
            touch = distance < 2e-3
            y[touch] = self.road.pos[self.road_outline][nearest[touch], 1]
            for point, p, q in splits:
                y[point] = (y[p] + y[q]) / 2
            zone = self.zone(points[tris].mean(axis=1))
            for k, name in enumerate(zones):
                if (zone == k).any():
                    chunks[name].append((points, y, normal, tris[zone == k]))
        for part, removed in zip(owners, masks):
            part.tris = part.tris[~removed]
        for name, pieces in chunks.items():
            if not pieces:
                continue
            base = np.cumsum([0] + [len(p[0]) for p in pieces])
            xy, y, normal = (np.concatenate([p[k] for p in pieces]) for k in range(3))
            tris = np.concatenate([p[3] + b for p, b in zip(pieces, base)])
            uv = np.column_stack([xy[:, 0], -xy[:, 1]]) * UV
            self.source.ground.append(self.new_part(self.parts[name][0], xy, y, normal, uv, tris))

    def guides(self):
        """Points the ground's triangles follow: the lines where its surface changes."""
        n = np.arange(self.a + 2, self.b - 2, 1.0)
        lines = [self.new.offset(n, sign * (self.edge[sign](n) + d)) for sign in (1, -1) for d in (1.0, 2.0, 3.0)]
        lines += [np.asarray(line.segmentize(1.0).coords) for line in self.surface_lines()]
        points = np.vstack(lines)
        keep = np.ones(len(points), bool)
        for i, j in cKDTree(points).query_pairs(0.6):
            if keep[i]:
                keep[j] = False
        return points[keep]

    # ---- surfaces

    def surfaces_plan(self):
        """Gravel traps outside the three corners, and the paving behind Turn 11's barrier."""
        n = np.arange(self.a, self.b, 1.0)
        trap = (n >= 112) & (n <= 246)
        inner = self.edge[1](n) + curve({112: 6.0, 135: 3.4, 180: 2.6, 230: 2.6, 246: 5.0})(n)
        outer = self.armco[1](n) - 0.4
        inner, outer = np.minimum(inner, outer), np.maximum(inner, outer)
        first = Polygon(np.vstack([self.new.offset(n[trap], inner[trap]), self.new.offset(n[trap], outer[trap])[::-1]]))
        trap = n >= 408
        inner = self.edge[-1](n) + curve({408: 6.6, 425: 3.4, 445: 2.6, 480: 2.6, 515: 2.75, 552: 2.75})(n)
        outer = np.where(n < 476, self.armco[-1](n) - 0.4, 0.0)
        outer = np.maximum(inner, outer)
        second = Polygon(np.vstack([self.new.offset(n[trap], -inner[trap]),
                                    self.new.offset(n[trap], -outer[trap])[::-1]]))
        # West of the new corner the old trap stays as far out as it was.
        source = self.source
        old = source.triangles[source.codes == "HDG+"]
        old = old[shapely.contains_xy(self.ground_reach, *plan(source.vertices[old].mean(axis=1)).T)]
        old = shapely.union_all(shapely.polygons(plan(source.vertices[old])), grid_size=1e-3)
        rest = n >= 440
        beside = Polygon(np.vstack([self.new.offset(n[rest], -inner[rest]),
                                    self.new.offset(n[rest], np.full(rest.sum(), -45.0))[::-1]]))
        second = unary_union([second.buffer(0), old.intersection(beside.buffer(0))])
        self.gravel = unary_union([first.buffer(0), second]).buffer(0.6).buffer(-3.4).buffer(2.8)
        behind = (n >= 172) & (n <= 232)
        paving = Polygon(np.vstack([self.new.offset(n[behind], self.armco[1](n[behind]) + 2.4),
                                    self.new.offset(n[behind], self.armco[1](n[behind]) + 40)[::-1]])).buffer(0)
        paved = [Polygon(t) for part in self.parts["zan_offtrack_a"] for t in plan(part.pos)[
            part.tris[shapely.contains_xy(self.region, *plan(part.pos[part.tris].mean(axis=1)).T)]]]
        self.paving = paving.intersection(unary_union(paved).buffer(0.05)).buffer(0)
        for shape in (self.gravel, self.paving):
            shapely.prepare(shape)

    def surface_lines(self):
        shapes = [self.gravel, self.paving]
        return [LineString(g.exterior.coords) for s in shapes for g in getattr(s, "geoms", [s]) if not g.is_empty]

    def zone(self, xy):
        """0 grass, 1 ground whose fourth layer is gravel, 2 paving."""
        out = np.zeros(len(xy), int)
        near = self.gravel.buffer(3.0)
        out[shapely.contains_xy(near, xy[:, 0], xy[:, 1])] = 1
        out[shapely.contains_xy(self.paving, xy[:, 0], xy[:, 1])] = 2
        return out

    # ---- parts of the old track on the new edges

    def _old_edges(self):
        """Lateral of the old road's sides by arc position, one metre apart."""
        points = np.concatenate([plan(p.pos[np.unique(p.tris)]) for p in self.parts["zan_track_a"]
                                 + self.parts["zan_track_b"]])
        s, lateral = self.old.project(points)
        near = np.abs(lateral) < 15
        cell = np.floor(s[near]).astype(int)
        size = int(self.old.length) + 2
        low, high = np.full(size, np.inf), np.full(size, -np.inf)
        np.minimum.at(low, cell, lateral[near])
        np.maximum.at(high, cell, lateral[near])
        at = np.arange(size) + 0.5
        self.old_edge = {}
        for sign, values in ((1, high), (-1, -low)):
            values = maximum_filter1d(values, 3)
            ok = np.isfinite(values)
            values = np.interp(at, at[ok], values[ok])
            self.old_edge[sign] = lambda x, v=gaussian_filter1d(values, 2.0): np.interp(x, at, v)

    def road_edge(self, sign, n):
        """Lateral distance of the ribbon's side."""
        return sign * np.interp(n, self.ribbon_n, self.ribbon_edges[:, 0 if sign < 0 else 1])

    def _arc(self, path, distance, start, stop):
        at = np.arange(start, stop + 0.25, 0.5)
        points = path.offset(at, distance(at))
        return at, np.concatenate([[0.0], np.cumsum(np.linalg.norm(np.diff(points, axis=0), axis=1))])

    def carry(self, old_range, side, n, to, stretch=1.0):
        """Function moving points of the old track beside road side `side` between arc
        positions `old_range` to side `to` of the new road, starting at `n` (or ending there,
        when negative): distances from the road's side, and along it, stay."""
        first, last = old_range
        margin = 6
        s, s_arc = self._arc(self.old, lambda x: side * self.old_edge[side](x), first - margin, last + margin)
        grid, n_arc = self._arc(self.new, lambda x: to * self.road_edge(to, x), 0, self.new.length)
        at = lambda x: np.interp(x, s, s_arc)
        if n > 0:
            origin = np.interp(n, grid, n_arc) - at(first) * stretch
        else:
            origin = np.interp(-n, grid, n_arc) - at(last) * stretch

        def move(xy):
            along, lateral = self.old.project(xy)
            out = lateral * side - self.old_edge[side](along)
            new = np.interp(origin + at(along) * stretch, n_arc, grid)
            return self.new.offset(new, to * (self.road_edge(to, new) + out))
        return move, side * to < 0

    def transplant(self, part, chosen, move, mirrored, lift=0.0):
        """Copies triangles of a ground part through a plan mapping, at the same height over
        the ground."""
        tris = part.tris[chosen]
        if not len(tris):
            return None
        used, tris = np.unique(tris, return_inverse=True)
        tris = tris.reshape(-1, 3)
        xy = plan(part.pos[used])
        moved = move(xy)
        over = part.pos[used, 1] - self.relief.at(xy) + lift
        pos = world(moved, self.height(moved) + over)
        # Normals turn with the mapping's own local frame.
        east, north = move(xy + [0.05, 0]) - moved, move(xy + [0, 0.05]) - moved
        east, north = (v / np.linalg.norm(v, axis=1, keepdims=True) for v in (east, north))

        def turn(v):
            flat = east * v[:, :1] - north * v[:, 2:3]
            return np.column_stack([flat[:, 0], v[:, 1], -flat[:, 1]])
        ground_old, ground_new = self.relief.normals(xy), self.after.normals(moved)
        normal = turn(part.normal[used, :3] - ground_old) + ground_new
        normal /= np.linalg.norm(normal, axis=1, keepdims=True)
        tangent = np.column_stack([turn(part.tangent[used, :3]), part.tangent[used, 3] * (-1 if mirrored else 1)])
        maps = [m[used].copy() for m in part.maps]
        maps[0][:, 2:4] = self.macro_uv(moved)
        out = replace(part, pos=pos, normal=np.column_stack([normal, np.zeros(len(pos))]), tangent=tangent, maps=maps,
                      weights=None if part.weights is None else part.weights[used],
                      tris=tris[:, ::-1] if mirrored else tris)
        self.source.ground.append(out)
        return out

    # old kerb between arc positions, its side; where it starts on the new line (negative: ends), side
    KERBS = [((1893, 1938), -1, 190, -1),       # Turn 11, inside
             ((1702, 1759), 1, 238, 1),         # Turn 12, inside
             ((3204, 3284), 1, 284, -1),        # Turn 12, exit
             ((3485, 3557), 1, 424, 1),         # Turn 13, inside
             ((3553, REJOIN), -1, None, -1)]    # Turn 13, exit: the old one, up to where it still lies

    def build_kerbs(self):
        """The game's kerbs moved to the new edges; `kerbed` holds their (side, first, last)."""
        originals = [p for name, parts in self.parts.items() if KERB.match(name) for p in parts]
        copies = []
        self.kerb_moves, self.kerbed = [], []
        for (first, last), side, n, to in self.KERBS:
            move, mirrored = self.carry((first, last), side, -self.b if n is None else n, to)
            self.kerb_moves.append(((first, last), side, move, mirrored))
            for part in originals:
                s, lateral = self.old.project(plan(part.pos[part.tris].mean(axis=1)))
                chosen = (s > first) & (s < last) & (lateral * side > 0) & (np.abs(lateral) < 16)
                if n is None:
                    chosen &= self._side(self.row_b, plan(part.pos[part.tris].mean(axis=1))) < 0
                if chosen.any():
                    copies.append((part, chosen, move, mirrored, to))
        for part, chosen, move, mirrored, to in copies:
            new = self.transplant(part, chosen, move, mirrored)
            if short(part) != "zan_rumble_blend":
                n, lateral = self.new.project(plan(new.pos))
                self.kerbed.append((to, n.min(), n.max(), (np.abs(lateral) - self.road_edge(to, n)).max(),
                                    short(part).startswith("zan_kerb")))
        for part in originals:
            part.tris = part.tris[~self.changed(plan(part.pos[part.tris].mean(axis=1)), verge=16.0)]

    def sweep(self, name, side, n, offsets, v, per_metre, lift):
        """A band of a decal along a side of the new road: columns `offsets` metres beyond
        the road's side with texture rows `v`."""
        offsets = np.broadcast_to(np.asarray(offsets, float), (len(n), len(v)))
        lateral = side * (self.road_edge(side, n)[:, None] + offsets)
        xy = self.new.offset(np.repeat(n, len(v)), lateral.ravel())
        steps = np.linalg.norm(np.diff(xy.reshape(len(n), -1, 2)[:, 0], axis=0), axis=1)
        along = np.concatenate([[0], np.cumsum(steps)])
        uv = np.column_stack([np.repeat(along * per_metre, len(v)), np.tile(v, len(n))])
        tris = strip(len(n), len(v))
        if (offsets[0, -1] - offsets[0, 0]) * side < 0:
            tris = tris[:, ::-1]
        self.source.ground.append(self.new_part(self.parts[name][0], xy, self.height(xy) + lift, self.after.normals(xy),
                                                uv, tris))

    def build_edges(self):
        """The white lines and the tufts of grass along the road's sides."""
        n = np.arange(self.a - 0.3, self.b + 0.5, 0.75)
        for side in (1, -1):
            self.sweep("zan_line_c", side, n, [-0.241, -0.065], [0.937, 0.071], 0.727, 0.012)
            beyond = np.zeros(len(n))
            covered = np.zeros(len(n), bool)
            for to, first, last, width, solid in self.kerbed:
                on = (n > first) & (n < last) & (to == side)
                if solid:
                    beyond[on] = np.maximum(beyond[on], width - 0.12)
                else:
                    covered |= on
            breaks = np.diff(covered.astype(int)).astype(bool) | (np.abs(np.diff(beyond)) > 0.1)
            for run in np.split(np.arange(len(n)), np.flatnonzero(breaks) + 1):
                if len(run) > 2 and not covered[run[0]]:
                    offsets = np.array([-0.1, -0.07, -0.04, -0.01, 0.095, 0.198, 0.301]) + beyond[run][:, None]
                    self.sweep("zan_bridge_a_01", side, n[run], offsets,
                               [0.243, 0.235, 0.228, 0.22, 0.194, 0.169, 0.143], 0.342, 0.014)

    # skid marks of the old track: arc positions, where they start on the new line, metres per metre, mirrored
    SKIDS = [((285, 575), 62, 0.783, True), ((3458, 3603), 400, 151.0 / 145, False)]

    def build_marks(self):
        """Skid marks for the new braking zones; what lay on the old road goes."""
        copies = []
        for name in ("zan_skids_a", "zan_blend_d", "zan_line_a", "zan_line_b", "zan_line_c", "zan_bridge_a_01"):
            for part in self.parts.get(name, []):
                middle = plan(part.pos[part.tris].mean(axis=1))
                if name == "zan_skids_a":
                    s, lateral = self.old.project(middle)
                    for (first, last), n, scale, mirrored in self.SKIDS:
                        sign = -1 if mirrored else 1
                        new = n + (s - first) * scale
                        limit = np.where(lateral * sign > 0, self.road_edge(1, new), self.road_edge(-1, new))
                        chosen = (s > first) & (s < last) & (np.abs(lateral) < limit - 0.6)

                        def move(xy, first=first, n=n, scale=scale, sign=sign):
                            along, across = self.old.project(xy)
                            return self.new.offset(n + (along - first) * scale, across * sign)
                        copies.append((part, chosen, move, mirrored))
                gone = self.changed(middle, verge=16.0)
                copies.append((part, gone, None, None))
        for part, chosen, move, mirrored in copies:
            if move is not None:
                self.transplant(part, chosen, move, mirrored)
        for part, chosen, move, _ in copies:
            if move is None:
                part.tris = part.tris[~chosen]

    # ---- splat and macro maps

    STRAIGHT = 3300.0, 3430.0          # old straight whose verge and road tone the new road takes

    def paint(self):
        """Repaints the splat map (which ground layer shows) and the macro map (its colour)
        for the new layout, out of what the game has painted next to it."""
        ground = self.source.materials.source(self.parts["zan_bm_track_a"][0].material)
        paths = [self.source.surfaces.dds(ground.textures[key]) for key in ("blendMap", "macroMap")]
        images = [load_rgba(p).astype(np.float32) for p in paths]
        x0, y0, x1, y1 = self.ground_hole.bounds
        maps = [GroundMap(image, 1 / MACRO, (x0 - 4, y0 - 4, x1 + 4, y1 + 4)) for image in images]
        xy = maps[0].xy
        flat = xy.reshape(-1, 2)
        pixel = maps[0].pixel
        inside = shapely.contains_xy(self.ground_hole, flat[:, 0], flat[:, 1]).reshape(xy.shape[:2])
        amount = smoothstep(distance_transform_edt(inside) * pixel, 0.0, 2.2)

        # What was there: mown verge, gravel, road, or land the track never touched.
        s, lateral = self.old.project(flat)
        side = np.where(lateral > 0, 1, -1)
        gap = np.abs(lateral) - np.where(side > 0, self.old_edge[1](s), self.old_edge[-1](s))
        gap = gap.reshape(xy.shape[:2])
        verge = np.zeros(len(flat), bool)
        for part in self.old_parts["zan_bm_track_a"] + self.old_parts["zan_bm_track_b"]:
            verge |= covered(flat, part, (x0 - 4, y0 - 4, x1 + 4, y1 + 4))
        verge = verge.reshape(xy.shape[:2])
        soil = gaussian_filter(maps[0].window[..., 2], 1.0)
        mown = (gaussian_filter(maps[1].window[..., 1] - maps[1].window[..., 0], 1.0) > 0.055) & (
            gaussian_filter(maps[0].window[..., 1], 3.0) < 0.3)
        lawn = distance_transform_edt(verge & mown & (soil < 0.2) & (gap > 2.5)) * pixel
        sand = distance_transform_edt(verge & (soil > 0.85) & (gap > 2.0)) * pixel
        lawn_centres, sand_centres = xy[lawn > 3.4], xy[sand > 4.2]

        n, across = self.new.project(flat)
        to = np.where(across > 0, 1, -1)
        edge = np.where(to > 0, self.edge[1](n), self.edge[-1](n))
        beyond = np.abs(across) - edge
        first, last = self.STRAIGHT
        along = first + np.abs((n % (2 * (last - first))) - (last - first))
        old_side = np.where(to > 0, self.old_edge[1](along), self.old_edge[-1](along))
        lateral_there = to * np.where(beyond < 0, np.abs(across) / edge * old_side, old_side + beyond)
        there = self.old.offset(along, lateral_there).reshape(xy.shape)
        on_track = ((n > self.a - 2) & (n < self.b + 2)).reshape(xy.shape[:2])
        beyond = np.where(on_track, beyond.reshape(xy.shape[:2]), 99.0)
        road = 1 - smoothstep(beyond, 2.4, 4.4)

        ends = []
        for at in (self.a - 0.8, self.b + 0.8):
            spot = self.new.offset(np.full(len(flat), at), across).reshape(xy.shape)
            ends.append((spot, (1 - smoothstep(np.abs(n - at), 2.0, 55.0)).reshape(xy.shape[:2])))

        wander = value_noise(xy, 2.2, 5) * 0.45 + value_noise(xy, 0.7, 6) * 0.2
        signed = shapely.distance(self.gravel.boundary, shapely.points(flat)) * np.where(
            shapely.contains_xy(self.gravel, flat[:, 0], flat[:, 1]), 1, -1)
        trap = smoothstep(signed.reshape(xy.shape[:2]) + wander, -0.25, 0.35)

        natural = smoothstep(distance_transform_edt(~(verge | (soil > 0.3))) * pixel, 0.5, 4.0)
        # Between the new road's right side and the old track all is mown now.
        natural *= smoothstep(-across.reshape(xy.shape[:2]) - self.armco[-1](n).reshape(xy.shape[:2]), 0.0, 5.0)
        grass_from, sand_from = quilt(xy, lawn_centres, 3.2, 11), quilt(xy, sand_centres, 4.0, 23)
        for path, image, window in zip(paths, images, maps):
            grass, gravel = window.sample(grass_from), window.sample(sand_from)
            old = window.window.copy()
            value = grass + (old - grass) * natural[..., None]
            # Near the cuts the road keeps the tone it arrives with.
            tone = window.sample(there)
            for spot, near in ends:
                tone += (window.sample(spot) - tone) * near[..., None]
            value += (tone - value) * road[..., None]
            value += (gravel - value) * trap[..., None]
            value = old + (value - old) * amount[..., None]
            image[window.rows, window.columns] = value
            write_bc7(path, image)

    # ---- barriers, grandstands and furniture

    # piece, its length, metres behind the armco, and where along each side: (side, first, last)
    CHAINS = [("core_armco_a_main", 4.0, 0.0, [(-1, 78.4, 475.3), (1, 69.6, 511.5)]),
              ("core_wire_fence_d_main", 3.6, 1.65, [(-1, 97.0, 432), (1, 52.5, 508)]),
              ("core_barr_fence_standard_b", 4.0, None, [(-1, 171.0, 474.0), (1, 120, 234)]),
              ("physical_tyres_base_a", 4.0, -0.9, [(-1, 428, 473.4), (1, 152, 226)]),
              ("tecpro_dynamic_main_a", 1.49, -3.2, [(-1, 433, 472.5), (1, 158, 221)])]
    PIECES = re.compile(r"core_(armco|wire_fence|barr_fence|concrete|trestle)|fence_standard|physical_tyres|tecpro")
    STAND = "zan_building_grandstand_g_"

    # The curved grandstand of the old corner goes round the outside of Turn 11: its outline
    # in plan, and the turn (degrees, about a point) and shift that set its front row along the
    # new gravel trap's fence. What stood there takes the grandstand's old place.
    CURVED_STAND = [(-304.1, -84.6), (-276.1, -44.0), (-243.9, -31.3), (-210.9, -25.6), (-167.3, -46.2),
                    (-178.2, -69.4), (-214.5, -52.4), (-237.1, -56.3), (-259.2, -65.1), (-276.6, -90.1),
                    (-272.9, -109.0), (-298.1, -114.2)]
    STAND_TURN, STAND_PIVOT, STAND_SHIFT = 78.28, np.array([-215.0, -105.0]), np.array([-24.11, -65.31])

    def to_stand(self, xy, back=False):
        """Plan points of the curved stand's old place in its new one, or the way `back`."""
        c, s = math.cos(math.radians(self.STAND_TURN)), math.sin(math.radians(self.STAND_TURN))
        turn = np.array([[c, s], [-s, c]])
        if back:
            return (xy - self.STAND_SHIFT - self.STAND_PIVOT) @ turn.T + self.STAND_PIVOT
        return (xy - self.STAND_PIVOT) @ turn + self.STAND_PIVOT + self.STAND_SHIFT

    def _models(self):
        """(names, plan positions, matrices) of the world's entries, "" for the unplaced."""
        names, matrices = [], []
        for _, parts, matrix in self.source.world:
            model = parts.get("Model", {}).get("model")
            names.append(model.split("?")[0].rsplit("/", 1)[-1][:-4]
                         if model and "transform" in parts.get("WorldObject", {}) and matrix[3, 1] > -5000 else "")
            matrices.append(matrix)
        matrices = np.array(matrices)
        return np.array(names), plan(matrices[:, 3, :3]), matrices

    def footprint(self, model, matrix):
        """Plan outline of a placed model: the smallest rectangle round it."""
        corners = [plan(sub.streams["position", 0][np.unique(sub.tris), :3] @ matrix[:3, :3] + matrix[3, :3])
                   for sub in self.source.models.get(model) if ("position", 0) in sub.streams and len(sub.tris)]
        return shapely.MultiPoint(np.vstack(corners)).minimum_rotated_rectangle if corners else shapely.Point(
            plan(matrix[3, :3]))

    def behind(self, name, side, n):
        """Lateral distance of a chain."""
        wall = self.armco[side](n)
        back = next(c[2] for c in self.CHAINS if c[0] == name)
        if back is None:  # the spectators' fence runs into the old ones at both ends
            back = curve({171: 7.6, 187: 4.3, 440: 4.3, 474: 3.6})(n) if side < 0 else 4.2
        return wall + back

    def clear_zone(self):
        """Where nothing of the old track may stand: from fence to fence of the new road, the
        old road between its armcos, and the grandstand sections the road now takes."""
        n = np.arange(self.a + 8, self.b, 1.0)
        out = [self.armco[1](n) + curve({70: 2.6, 118: 2.6, 124: 5.4, 232: 5.4, 240: 3.0, 551: 3.0})(n),
               self.armco[-1](n) + curve({70: 0.5, 90: 0.5, 97: 2.6, 165: 2.6, 187: 6.6, 470: 6.6, 474: 0.5, 551: 0.5})(n)]
        left = np.where(n < 78, 9.0, np.where(n > 474.5, 22.0, out[1]))
        right = np.where(n > 511, 9.0, out[0])
        road = Polygon(np.vstack([self.new.offset(n, right), self.new.offset(n, -left)[::-1]])).buffer(0)
        s = np.arange(LEAVE + 19, REJOIN - 38, 1.0)
        old = LineString(self.old.frame(s)[0]).buffer(13.6, cap_style="flat")
        ring = Polygon(np.vstack([self.old.frame(s)[0], self.new.frame(n[::-1])[0]])).buffer(0)
        self.clear = unary_union([road, old])
        self.infield = ring.difference(self.clear)
        for shape in (self.clear, self.infield):
            shapely.prepare(shape)

    def place_objects(self):
        self.clear_zone()
        self.stand_from = Polygon(self.CURVED_STAND)
        self.stand_to = Polygon(self.to_stand(np.array(self.CURVED_STAND)))
        for shape in (self.stand_from, self.stand_to):
            shapely.prepare(shape)
        world_list = self.source.world
        names, xy, matrices = self._models()
        across, up = plan(matrices[:, 0, :3]), matrices[:, 3, 1]
        index = np.arange(len(names))
        placed_model = names != ""
        template = {}

        def entry(name, matrix, like=None):
            if like is None:
                like = template.setdefault(name, next(i for i in index if names[i] == name))
            instance, parts, _ = world_list[like]
            return [instance, parts, matrix]

        ground_before = np.zeros(len(names))
        near = placed_model & shapely.contains_xy(self.ground_reach.buffer(30), xy[:, 0], xy[:, 1])
        ground_before[near] = self.relief.at(xy[near])
        added = []

        def reseat(k, n, lateral, turn=0.0):
            """Entry `k` standing as it did beside the old line, beside the new one."""
            _, f_old, _ = self.old.frame(self.old.project(xy[k:k + 1])[0])
            _, f_new, _ = self.new.frame(np.array([float(n)]))
            spot = self.new.offset(np.array([float(n)]), np.array([float(lateral)]))
            matrix = turned(matrices[k], math.atan2(f_new[0, 1], f_new[0, 0]) - math.atan2(f_old[0, 1], f_old[0, 0])
                            + math.radians(turn))
            matrix[3, :3] = (spot[0, 0], self.height(spot)[0] + up[k] - self.relief.at(xy[k:k + 1])[0], -spot[0, 1])
            added.append(entry(names[k], matrix, k))

        def nearest(name, s, lateral):
            spot = self.old.offset(np.array([float(s)]), np.array([float(lateral)]))
            found = index[names == name]
            return found[np.linalg.norm(xy[found] - spot, axis=1).argmin()]

        # Grandstand sections the road, its run-off or the curved stand's new place needs.
        gone = np.zeros(len(names), bool)
        behind_fence = np.arange(250.0, 400.0)
        room = unary_union([self.clear, LineString(self.new.offset(behind_fence, -self.behind(
            "core_barr_fence_standard_b", -1, behind_fence)))])
        lengths = {"mid": 19.45, "start": 9.12, "end": 7.6}
        lost = []
        for k in index[np.char.startswith(names.astype(str), self.STAND)]:
            length = lengths.get(names[k][len(self.STAND):])
            if length is None:
                continue
            x = across[k] / np.linalg.norm(across[k])
            front = np.array([x[1], -x[0]])
            shape = Polygon([xy[k] + x * a + front * b
                             for a, b in ((0, -14), (length, -14), (length, 11.7), (0, 11.7))])
            if room.intersects(shape.buffer(-0.5)) or self.stand_to.buffer(8).intersects(shape):
                gone[k] = True
                lost.append(shape.buffer(0.8))
        self.lost_stands = unary_union(lost)
        shapely.prepare(self.lost_stands)

        # Everything else in the way.
        inside = shapely.contains_xy(self.clear, xy[:, 0], xy[:, 1])
        middle = xy + across * 2.0
        inside_piece = shapely.contains_xy(self.clear, middle[:, 0], middle[:, 1])
        piece = np.array([bool(self.PIECES.match(n)) for n in names])
        on_lost = shapely.contains_xy(self.lost_stands.buffer(3.5), xy[:, 0], xy[:, 1]) & (names == "flag_02_c")
        big = np.char.find(names.astype(str), "sky_dome") >= 0
        s, lateral = self.old.project(xy)
        stand = np.char.startswith(names.astype(str), self.STAND)
        gone |= placed_model & ~stand & ~big & np.where(piece, inside_piece, inside | on_lost)
        # The old corner's own barriers: its island, its inner side, its armcos.
        island = shapely.contains_xy(self.infield, middle[:, 0], middle[:, 1])
        gone |= piece & island
        old_side = piece & (s > LEAVE + 19) & (s < REJOIN - 38) & (np.abs(lateral) < 26)
        fence = np.array([n.startswith(("core_barr_fence", "fence_standard")) for n in names])
        gone |= piece & ~fence & (s > 3190) & (s < 3300) & (np.abs(lateral) < 34)
        gone |= old_side & ~fence & shapely.contains_xy(self.ground_hole.buffer(4), xy[:, 0], xy[:, 1])

        # Trackside furniture moves along.
        for k_from, moves in (
                (("zan_dressing_marshal_hut_a", 3219, 12.1), [(146, 1, 4.6, 0)]),
                (("zan_dressing_marshal_hut_a", 3088.3, -16.3), [(92.7, -1, 3.0, 0)]),
                (("zan_dressing_marshal_hut_a", 3081, -14.9), [(83.5, -1, 3.2, 0)]),
                (("electric_box_02_a", 3083.8, -12.5), [(87.4, -1, 1.2, 0)]),
                (("electric_box_01_a", 3084.7, -12.6), [(88.7, -1, 1.2, 0)]),
                (("electric_box_02_a", 3077.3, -12.2), [(79.6, -1, 1.2, 0)]),
                (("f_marker_f", 3079.2, -11.4), [(81.0, -1, 0.9, 0)]),
                (("zan_dressing_marshal_hut_a", 3470.6, -11.9), [(394, 1, 4.4, 180)]),
                (("core_veh_truck_jumbotron_02_a", 3370, 25.6), []),
                (("lights_marshal_a", 3432.7, -12.3), [(386, -1, 0.9, 0)]),
                (("lights_marshal_b", 3235.9, 9.8), [(252, 1, 0.9, 0), (112, 1, 0.9, 0)]),
                (("f_marker_f", 3467.3, -10.4), [(398, -1, 0.8, 0)]),
                (("f_marker_f", 3428.6, 10.0), [(300, 1, 0.8, 0), (150, 1, 0.8, 0)]),
                (("electric_box_02_a", 3215.3, 12.3), [(142, 1, 3.2, 0)]),
                (("core_event_camscaffold_01_a", 3259, -21), [(206, -1, 7.0, 90)]),
                (("camscaffold_man_a", 3259.2, -20.8), [(206, -1, 7.0, 90)]),
                (("zan_dressing_gantry_b", 3377.3, -0.5), [(330, 0, 0.0, 0)])):
            k = nearest(*k_from)
            for n, side, back, turn in moves:
                reseat(k, n, side * (self.armco[side](n) + back) if side else 0.0, turn)
            gone[k] = True
        # Brake boards count down to the new turn-in points; the 150 m before Turn 13 are still
        # in Turn 12.
        for board, s_old in ((150, 2943), (100, 2995), (50, 3050)):
            k = nearest("dynamic_sponsor_brake_a", s_old, -9.5)
            n = 175.0 - board
            reseat(k, n, -self.edge[-1](n) - (3.4 if n < 60 else 2.2))
            gone[k] = True
        for board, s_old in ((150, 3324), (100, 3371.6), (50, 3423.5)):
            for side in (1, -1):
                k = nearest("dynamic_brake_marker_a", s_old, side * 7.6)
                n = 420.0 - board
                if board < 150:
                    reseat(k, n, side * (self.edge[side](n) + (3.6 if side < 0 else 2.0)))
                gone[k] = True
        # Screens stay in sight of the stands that face them.
        for name, spot, move in (("jumbotron_screen_a", (3402.7, -20.5), (-23, 6)),
                                 ("core_kit_jumbotron_a_tri_b", (3243, -16.7), (14, 24))):
            k = nearest(name, *spot)
            target = xy[k] + move
            matrix = matrices[k].copy()
            matrix[3, :3] = target[0], self.height(target[None])[0] + up[k] - ground_before[k], -target[1]
            added.append(entry(name, matrix, k))
            gone[k] = True

        # The curved stand with its flags and what stands under it changes places with the
        # motorhomes, cabins and fences on its new site.
        with_stand = names == self.STAND + "corner"
        with_stand |= np.isin(names, ("flag_02_c", "portaloo_b")) & shapely.contains_xy(
            self.stand_from.buffer(2.5), xy[:, 0], xy[:, 1])
        displaced = np.zeros(len(names), bool)
        reach = self.stand_to.buffer(30)
        nearby = placed_model & ~gone & ~with_stand & ~big & ~stand & shapely.contains_xy(reach, xy[:, 0], xy[:, 1])
        for k in index[nearby]:
            displaced[k] = self.stand_to.buffer(0.7).intersects(self.footprint(world_list[k][1]["Model"]["model"],
                                                                               matrices[k]))
        site = unary_union([Polygon(t) for part in self.old_parts["zan_offtrack_a"] for t in plan(part.pos)[part.tris[
            shapely.contains_xy(self.stand_from.buffer(14), *plan(part.pos[part.tris].mean(axis=1)).T)]]]).buffer(0.05)
        shapely.prepare(site)
        standing = [self.footprint(world_list[k][1]["Model"]["model"], matrices[k])
                    for k in index[placed_model & ~gone & ~with_stand & ~displaced & ~big & shapely.contains_xy(
                        self.stand_from.buffer(35), xy[:, 0], xy[:, 1])]]
        steps = sorted(((dx, dy) for dx in np.arange(-45, 46.0) for dy in np.arange(-45, 46.0)),
                       key=lambda d: math.hypot(*d))
        for chosen, back in ((with_stand, False), (displaced, True)):
            chosen = index[chosen & ~gone]
            if back:  # the largest first: later ones make room for them, fences last
                size = {k: self.footprint(world_list[k][1]["Model"]["model"], matrices[k]).area
                        - 1e3 * names[k].startswith("privacy") for k in chosen}
                chosen = sorted(chosen, key=lambda k: -size[k])
            for k in chosen:
                matrix = turned(matrices[k], math.radians(-self.STAND_TURN if back else self.STAND_TURN))
                spot = self.to_stand(xy[k:k + 1], back)
                lift_by = 0.0 if stand[k] else self.relief.at(spot)[0] - self.relief.at(xy[k:k + 1])[0]
                matrix[3, :3] = spot[0, 0], up[k] + lift_by, -spot[0, 1]
                gone[k] = True
                if back:
                    # Aside, as little as it takes to stand clear of its new neighbours.
                    shape = self.footprint(world_list[k][1]["Model"]["model"], matrix).buffer(0.25)
                    fence_piece = names[k].startswith("privacy")
                    tree = shapely.STRtree(standing)
                    for step in steps[:1] if fence_piece else steps:
                        there = shapely.transform(shape, lambda p, step=step: p + step)
                        if not len(tree.query(there, predicate="intersects")) and site.contains(there):
                            break
                    else:
                        if not fence_piece:
                            raise ValueError(f"no room for {names[k]} on the curved stand's old site")
                        if len(tree.query(shape.buffer(-0.35), predicate="intersects")):
                            continue
                        step = steps[0]  # a fence may touch what it encloses
                    matrix[3, 0] += step[0]
                    matrix[3, 2] -= step[1]
                    if not fence_piece:
                        standing.append(shapely.transform(shape, lambda p, step=step: p + step))
                added.append(entry(names[k], matrix, k))

        # What stays on reshaped ground keeps standing on it.
        reshaped = placed_model & ~gone & ~stand & ~big & shapely.contains_xy(self.ground_hole, xy[:, 0], xy[:, 1])
        lift = np.zeros(len(names))
        lift[reshaped] = self.height(xy[reshaped]) - ground_before[reshaped]

        self.walls = []
        for name, pitch, _, runs in self.CHAINS:
            found = index[names == name]
            colours = {}
            for k in found:
                colours.setdefault(world_list[k][1]["Model"]["mat binding"].rsplit("=", 1)[-1], k)
            for side, first, last in runs:
                n = np.arange(first, last + 0.5, 0.5)
                line = self.new.offset(n, side * self.behind(name, side, n))
                if side > 0:
                    line = line[::-1]
                like = found[np.linalg.norm(xy[found] - line[len(line) // 2], axis=1).argmin()]
                for count, matrix in enumerate(chain(line, pitch, self.height)):
                    use = like
                    if name.startswith("tecpro"):
                        use = colours["red" if count // 6 % 2 else "grey"]
                    added.append(entry(name, matrix, use))
                if name.startswith(("core_armco", "physical_tyres", "tecpro")):
                    self.walls.append((name, line))

        keep = []
        for k, item in enumerate(world_list):
            if gone[k]:
                continue
            if lift[k]:
                matrix = item[2].copy()
                matrix[3, 1] += lift[k]
                item = [item[0], item[1], matrix]
            keep.append(item)
        kept = [item[2] for item in keep if self.PIECES.match(
            item[1].get("Model", {}).get("model", "").split("?")[0].rsplit("/", 1)[-1]) or "grandstand" in
            item[1].get("Model", {}).get("model", "")]
        self.place_boards(np.array([plan((m[3, :3] + m[0, :3] * at)[None])[0] for m in kept for at in (0.0, 2.0, 4.0)]))
        self.source.world = keep + added
        self.source.keep_spectators = self.spectators

    # New boards: material, side, first and last, metres in front of the armco, height.
    BOARDS = [("sp_panel_qatar_airways", 1, 69.6, 151.0, 0.10, 1.2), ("sp_tecpro_qatar_airways", 1, 158.4, 220.6, 3.53, 1.2),
              ("sp_panel_pirelli", 1, 228.0, 511.5, 0.10, 1.2), ("sp_panel_qatar_airways", -1, 78.4, 236.4, 0.10, 1.2),
              ("sp_panel_pirelli", -1, 236.4, 427.0, 0.10, 1.2), ("sp_tecpro_hash_dutchgp", -1, 433.4, 472.0, 3.53, 1.2)]

    def place_boards(self, stays):
        """Moves the models that stand where they were modelled with the reshaped corners, drops
        what hung on barriers that are gone (`stays`: plan points of those left) and puts sponsor
        boards on the new ones."""
        stays = cKDTree(stays)
        fixed = []
        for model in self.source.fixed:
            submeshes = []
            for sub in model.submeshes:
                used = np.unique(sub.tris)
                pos = sub.streams["position", 0][:, :3].copy()
                shift = self._warp(plan(pos[used]))
                pos[used] += np.column_stack([shift[:, 0], shift[:, 2], -shift[:, 1]])
                middle = plan(pos[sub.tris].mean(axis=1))
                s, lateral = self.old.project(middle)
                doubt = (s > LEAVE - 5) & (s < REJOIN + 5) & (np.abs(lateral) < 60)
                gone = shapely.contains_xy(self.clear, middle[:, 0], middle[:, 1])
                if "sponsor" in model.name:
                    gone = doubt & (stays.query(middle)[0] > 2.5)
                submeshes.append(type(sub)(sub.slot, {**sub.streams, ("position", 0): pos}, sub.tris[~gone]))
            model.submeshes = [sub for sub in submeshes if len(sub.tris)]
            if model.submeshes:
                fixed.append(model)
        like = next(model for model in fixed if "sponsor" in model.name)
        slots = {name.rsplit("/", 1)[-1].removesuffix(".material"): slot for slot, name in like.binding.items()}
        kind = type(like.submeshes[0])
        added = []
        for material, side, first, last, front, height in self.BOARDS:
            pictures = max(round((last - first) / (4 * height)), 1)  # 4:1, three quads each
            n = np.linspace(first, last, 3 * pictures + 1)
            line = self.new.offset(n, side * (self.armco[side](n) - front))
            step = np.gradient(line, axis=0)
            step /= np.linalg.norm(step, axis=1, keepdims=True)
            out = -side * np.column_stack([step[:, 1], -step[:, 0]])  # towards the road
            along = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))]) / height
            u = along if side < 0 else along[-1] - along  # read from the road
            ends = np.repeat(np.arange(len(n)), 2)[1:-1]  # both ends of every quad
            picture = np.tile(np.array([0, 1, 1, 2, 2, 3]) / 3, pictures)
            if side > 0:
                picture = 1 - picture
            ground = self.height(line)
            for facing, thick, v in ((1, 0.0, (0.0, 1.0)), (-1, -0.02, (1.05, 2.0))):
                xy = np.repeat((line + out * thick)[ends], 2, axis=0)
                y = np.column_stack([ground + height, ground])[ends].ravel()
                count = len(xy)
                normal, tangent = np.repeat(out[ends] * facing, 2, axis=0), np.repeat(-side * step[ends], 2, axis=0)
                quads = np.arange(0, count, 4)[:, None]
                tris = np.vstack([quads + [0, 1, 2], quads + [2, 1, 3]])
                pos = world(xy, y)
                a, b, c = (pos[tris[:, k]] for k in range(3))
                if (np.cross(b - a, c - a) * world(normal, np.zeros(count))[tris[:, 0]]).sum() < 0:
                    tris = tris[:, ::-1]
                added.append(kind(slots[material], {
                    ("position", 0): pos,
                    ("normal", 0): np.column_stack([world(normal, np.zeros(count)), np.zeros(count)]),
                    ("tangent", 0): np.column_stack([world(tangent, np.zeros(count)), np.ones(count)]),
                    ("texcoord", 0): np.column_stack([np.repeat(u[ends], 2), np.tile(v, len(ends)), np.zeros((count, 2))]),
                    ("texcoord", 1): np.column_stack([np.repeat(picture, 2), np.tile(v, len(ends))])},
                    tris))
        fixed.append(replace(like, name="new_sponsor_boards", submeshes=added))
        self.source.fixed = fixed

    def spectators(self, position):
        """(positions, turns, mask) of spectators: those of the curved stand and of its new site
        go with what they stand on, none stay on the new road or where a stand is gone."""
        position, turn = position.copy(), np.zeros(len(position))
        xy = plan(position)
        seated = position[:, 1] > 4.5
        lost = shapely.contains_xy(self.lost_stands, xy[:, 0], xy[:, 1]) & seated
        on_stand = shapely.contains_xy(self.stand_from.buffer(0.5), xy[:, 0], xy[:, 1]) & seated & ~lost
        in_way = shapely.contains_xy(self.stand_to.buffer(1.0), xy[:, 0], xy[:, 1]) & ~seated
        for chosen, back in ((on_stand, False), (in_way, True)):
            spot = self.to_stand(xy[chosen], back)
            position[chosen, 0], position[chosen, 2] = spot[:, 0], -spot[:, 1]
            turn[chosen] = math.radians(-self.STAND_TURN if back else self.STAND_TURN)
        moved = on_stand | in_way
        xy = plan(position)
        keep = ~lost & (moved | ~shapely.contains_xy(self.clear, xy[:, 0], xy[:, 1]))
        on = shapely.contains_xy(self.ground_hole, xy[:, 0], xy[:, 1]) & keep & ~moved
        if on.any():
            position[on, 1] += self.height(xy[on]) - self.relief.at(xy[on])
        return position, turn, keep

    # ---- Tarzan and Hugenholtz

    # side, how far it moves outward by arc position, metres that move with it, metres to fade out over
    WARPS = [(-1, {232: 0.0, 262: 1.3, 335: 1.3, 385: 0.0}, 0.6, 8.0),               # Tarzan: braking zone 15 m
             (1, {300: 0.0, 345: -1.0, 385: 0.0, 425: 0.9, 470: 0.0}, 1.2, 6.0),     # ... and a later, tighter apex
             (1, {898: 0.0, 928: 2.4, 985: 2.4, 1040: 0.0}, 3.0, 8.0)]               # Hugenholtz: the exit

    def _warp(self, xy):
        """Displacement (plan and height) of points beside the two reshaped corners."""
        out = np.zeros((len(xy), 3))
        s, lateral = self.old.project(xy)
        for side, amounts, along, fade in self.WARPS:
            on = np.flatnonzero((s > min(amounts)) & (s < max(amounts)) & (lateral * side > 0) & (np.abs(lateral) < 40))
            if not len(on):
                continue
            distance, edge = np.abs(lateral[on]), self.old_edge[side](s[on])
            weight = smoothstep(distance / edge, 0.3, 1.0) * (1 - smoothstep(distance - edge - along, 0.0, fade))
            move = curve(amounts)(s[on]) * weight
            # Outward along the surface: the banking goes on.
            slope = (self.relief.at(self.old.offset(s[on], side * (edge - 0.15)))
                     - self.relief.at(self.old.offset(s[on], side * (edge - 2.5)))) / 2.35
            _, _, right = self.old.frame(s[on])
            out[on, :2] += right * (side * move)[:, None]
            out[on, 2] += slope * move
        return out

    def warp(self):
        source = self.source
        moved = {}
        for part in source.ground:
            key = id(part.pos)
            if key not in moved:
                shift = self._warp(plan(part.pos))
                moved[key] = part.pos + np.column_stack([shift[:, 0], shift[:, 2], -shift[:, 1]])
        vertices = self._warp(plan(source.vertices))
        source.vertices = source.vertices + np.column_stack([vertices[:, 0], vertices[:, 2], -vertices[:, 1]])
        for part in source.ground:
            part.pos = moved[id(part.pos)]
        names, xy, matrices = self._models()
        small = np.array([bool(n) and "sky_dome" not in n and not n.startswith("zan_building") for n in names])
        shift = self._warp(xy)
        for k in np.flatnonzero(small & (np.abs(shift).max(axis=1) > 1e-3)):
            matrix = matrices[k].copy()
            matrix[3, :3] += [shift[k, 0], shift[k, 2], -shift[k, 1]]
            source.world[k][2] = matrix

    # ---- collision

    def build_collision(self, walls):
        """The game's physics terrain with the same hole and the same new ground; `walls` are
        its codes no wheel rolls on."""
        source = self.source
        vertices, tris, codes = source.vertices, source.triangles, source.codes
        middle = plan(vertices[tris].mean(axis=1))
        wall = np.isin(codes, walls)
        kerb = np.isin(codes, ("RMBL", "BUMP", "RMBO"))
        floor = ~wall & ~kerb
        hole, (removed,) = self.open_hole([(vertices, tris[floor], 45.0)])
        keep = np.ones(len(tris), bool)
        keep[np.flatnonzero(floor)[removed]] = False
        # The physics terrain ends a few metres from the old road: the floor goes on over the
        # rebuilt area, up to the triangles that stay.
        near = shapely.contains_xy(self.ground_reach, middle[:, 0], middle[:, 1])
        staying = shapely.union_all(shapely.polygons(plan(vertices[tris[keep & floor & near]])), grid_size=1e-4)
        hole = shapely.union_all([hole, self.region], grid_size=1e-4).difference(staying, grid_size=1e-4)
        hole = max(getattr(hole, "geoms", [hole]), key=lambda g: g.area)
        kept_edge = vertices[np.unique(tris[floor])]
        border = kept_edge[shapely.dwithin(hole.exterior, shapely.points(plan(kept_edge)), 0.01)]
        ribbon = plan(self.road.pos)
        guides = np.vstack([ribbon, self.guides()])
        points = np.ones(len(guides), bool)
        for i, j in sorted(cKDTree(guides).query_pairs(0.55)):
            if points[i]:
                points[j] = False
        xy, faces, splits = triangulate(hole, self.spacing, guides[points])
        y = self.border_heights(xy, border)
        for point, p, q in splits:
            y[point] = (y[p] + y[q]) / 2
        centre = xy[faces].mean(axis=1)
        n, lateral = self.new.project(centre)
        on_road = (np.abs(lateral) < np.where(lateral > 0, self.road_edge(1, n), self.road_edge(-1, n))) & (
            n > self.a - 3) & (n < self.b + 3)
        code = np.full(len(faces), "GRS+", dtype=codes.dtype)
        code[shapely.contains_xy(self.gravel, centre[:, 0], centre[:, 1])] = "HDG+"
        code[shapely.contains_xy(self.paving, centre[:, 0], centre[:, 1])] = "DDT+"
        code[on_road] = "SDT+"
        new = [(world(xy, y), faces, code)]

        # Kerbs lie over the ground.
        s, across = self.old.project(middle)
        for (first, last), side, move, mirrored in self.kerb_moves:
            chosen = kerb & (s > first) & (s < last) & (across * side > 0) & (np.abs(across) < 16)
            if last == REJOIN:
                chosen &= self._side(self.row_b, middle) < 0
            used, index = np.unique(tris[chosen], return_inverse=True)
            index = index.reshape(-1, 3)
            at = plan(vertices[used])
            moved = move(at)
            rise = vertices[used, 1] - self.relief.at(at)
            new.append((world(moved, self.height(moved) + rise), index[:, ::-1] if mirrored else index, codes[chosen]))
        keep &= ~(kerb & self.changed(middle, verge=16.0))

        # Walls: what stood along the old corner goes, every new barrier gets one.
        span = np.arange(LEAVE + 19, REJOIN - 38, 1.0)
        beside = LineString(self.old.frame(span)[0]).buffer(22, cap_style="flat")
        cleared = unary_union([self.clear, self.infield, beside.intersection(self.ground_hole.buffer(3))])
        keep &= ~(wall & shapely.contains_xy(cleared, middle[:, 0], middle[:, 1]))
        for name, line in self.walls:
            step = np.linalg.norm(np.diff(line, axis=0), axis=1)
            arc = np.concatenate([[0], np.cumsum(step)])
            at = np.linspace(0, arc[-1], max(2, int(arc[-1] / 3)))
            line = np.column_stack([np.interp(at, arc, line[:, k]) for k in range(2)])
            front = {"core_armco_a_main": 0.0, "physical_tyres_base_a": 0.51, "tecpro_dynamic_main_a": 0.31}[name]
            forward = np.gradient(line, axis=0)
            forward /= np.linalg.norm(forward, axis=1, keepdims=True)
            line = line + np.column_stack([forward[:, 1], -forward[:, 0]]) * front
            low = self.height(line)
            top = 1.2
            levels = [(low - 1.2, low + top, "SMET")] + ([(low + top, low + 30, "DEFA")] if front == 0 else [])
            for y0, y1, material in levels:
                k = np.arange(len(line) - 1)
                a, b, c, d = k, k + 1, k + len(line), k + 1 + len(line)
                # Facing right of the line, to the track.
                faces = np.vstack([np.column_stack([a, d, b]), np.column_stack([a, c, d])])
                pos = np.vstack([world(line, y0), world(line, y1)])
                normal = np.cross(pos[faces[0, 1]] - pos[faces[0, 0]], pos[faces[0, 2]] - pos[faces[0, 0]])
                if plan(normal) @ [forward[0, 1], -forward[0, 0]] < 0:
                    faces = faces[:, ::-1]
                new.append((pos, faces, np.full(len(faces), material, dtype=codes.dtype)))

        base = [len(vertices)]
        for pos, _, _ in new:
            base.append(base[-1] + len(pos))
        source.vertices = np.vstack([vertices] + [p for p, _, _ in new])
        source.triangles = np.vstack([tris[keep]] + [t + b for (_, t, _), b in zip(new, base)])
        source.codes = np.concatenate([codes[keep]] + [c for _, _, c in new])

    # ---- the AI's track

    def write_track(self):
        """track.json's centreline, widths and lines for the new layout."""
        track = self.source.track
        main = {k: np.array(v, float) for k, v in track["main"].items()}
        points, rights, widths = main["points"], main["right"], main["widths"]
        s, _ = self.old.project(points[:, [0, 2]])
        fastest = np.array(track["lines"]["fastest"]["lateral"], float)

        # Widened corners: the centre follows the middle of the road.
        shifts = {1: np.zeros(len(points)), -1: np.zeros(len(points))}
        for side, amounts, _, _ in self.WARPS:
            on = (s > min(amounts)) & (s < max(amounts))
            shifts[side][on] += curve(amounts)(s[on])
        middle = (shifts[1] - shifts[-1]) / 2
        points = points + rights * middle[:, None]
        widths = widths + np.outer((shifts[1] + shifts[-1]) / 2, [1, 1, 0, 0, 0, 0])
        widths[:, 2:4] = np.maximum(widths[:, 2:4], widths[:, :2])
        fastest = fastest - middle

        n = np.arange(self.a, self.b, 5.0)
        n = np.linspace(self.a, self.b, len(n) + 1)[1:-1]
        xy, _, right = self.new.frame(n)
        fall = self.fall(n)
        new_right = np.column_stack([right[:, 0], fall, right[:, 1]])
        edges = np.column_stack([self.road_edge(-1, n), self.road_edge(1, n)])
        outer = np.column_stack([self.armco[-1](n), self.armco[1](n)])
        before, after = s <= LEAVE + 1, s >= REJOIN - 1
        new_points = np.column_stack([xy[:, 0], self.profile(n, np.zeros(len(n))), xy[:, 1]])

        def joined(old, new):
            return np.concatenate([old[before], new, old[after]])
        points = joined(points, new_points)
        rights = joined(rights, new_right)
        widths = joined(widths, np.column_stack([edges, np.maximum(outer, edges), np.maximum(outer, edges)]))
        forward = np.roll(points, -1, axis=0) - np.roll(points, 1, axis=0)
        forward /= np.linalg.norm(forward, axis=1, keepdims=True)
        rights -= (rights * forward).sum(axis=1)[:, None] * forward
        rights /= np.linalg.norm(rights, axis=1, keepdims=True)
        ups = np.cross(forward, rights)

        fastest = joined(fastest, np.full(len(n), np.nan))
        fastest = racing_line(points[:, [0, 2]], rights[:, [0, 2]], widths[:, 0] - 1.2, widths[:, 1] - 1.2, fastest)
        line = Path(points[:, [0, 2]], closed=True)
        arc, _ = line.project(points[:, [0, 2]])
        apex = [410.0, *(line.project(self.new.frame(np.array([p]))[0])[0][0] for p in (208.0, 458.0))]
        inside, outside = fastest.copy(), fastest.copy()
        for at, side in zip(apex, (1, -1, 1)):  # right, left, right
            reach = smoothstep(arc, at - 230, at - 150) * (1 - smoothstep(arc, at + 15, at + 70))
            limit = np.where(side > 0, widths[:, 1], widths[:, 0]) - 1.6
            inside += (side * limit - inside) * reach
            limit = np.where(side > 0, widths[:, 0], widths[:, 1]) - 1.8
            outside += (-side * limit - outside) * reach
        smooth = lambda v: np.round(gaussian_filter1d(v, 3, mode="wrap"), 3).tolist()
        track["main"] = {"points": np.round(points, 4).tolist(), "right": np.round(rights, 4).tolist(),
                         "up": np.round(ups, 4).tolist(), "widths": np.round(widths, 3).tolist()}
        track["lines"] = {"fastest": {"lateral": np.round(fastest, 3).tolist()}, "inside": {"lateral": smooth(inside)},
                          "outside": {"lateral": smooth(outside)}}
        track["name"] = NAME
        track["_notes"] = [f"{track['_notes'][0]} Rebuilt from Turn 11 to Turn 13 and widened at Tarzan and Hugenholtz "
                           "by Tools/External/F1/zandvoort_plus.py; lines.inside and lines.outside take the inner and "
                           "the outer side into Tarzan, Turn 11 and Turn 13."]


def racing_line(points, rights, left, right, known):
    """Offsets of a loop of points within [-left, right] that bend least; `known` offsets
    (not NaN) more than eight points from an unknown one stay."""
    unknown = np.isnan(known)
    reach = np.zeros(len(known), bool)
    for k in range(-8, 9):
        reach |= np.roll(unknown, k)
    offset = np.where(unknown, 0.0, np.clip(known, -left, right))
    for _ in range(6000):
        at = points + rights * offset[:, None]
        bend = (np.roll(at, 2, 0) + np.roll(at, -2, 0) - 4 * (np.roll(at, 1, 0) + np.roll(at, -1, 0)) + 6 * at)
        offset = np.where(reach, np.clip(offset - 0.12 * (bend * rights).sum(axis=1), -left, right), offset)
    return offset


def rework(source):
    from import_f1_track import SURFACES
    layout = Layout(source)
    layout.warp()
    layout.cut()
    layout.shape_ground()
    layout.build_road()
    layout.surfaces_plan()
    layout.build_ground()
    layout.build_kerbs()
    layout.build_edges()
    layout.build_marks()
    layout.place_objects()
    layout.build_collision([code for code, surface in SURFACES.items() if surface is None])
    layout.write_track()
    layout.paint()
