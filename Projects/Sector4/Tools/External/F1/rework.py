"""Rebuilding part of an imported F1 25 track: geometry tools for the layouts in this
directory (zandvoort_plus.py), run through import_f1_track.py --layout.

A layout edits the track's source world before it is baked, so what it adds is made of the
track's own parts: its road, ground and kerb meshes swept along new edges, its barrier and
fence pieces chained along new lines, its splat and macro maps repainted.

Plan frame: (x, -z) of EGO world space, i.e. the engine's x and z seen from above with z
up; counter-clockwise triangles face up. Lateral offsets are positive to the right.

Requires numpy, scipy and shapely."""

import math
import shutil
import subprocess
import tempfile
from pathlib import Path as File

import numpy as np
import shapely
from PIL import Image
from scipy.interpolate import PchipInterpolator
from scipy.ndimage import distance_transform_edt, gaussian_filter, map_coordinates
from scipy.sparse import coo_matrix
from scipy.sparse.linalg import spsolve
from scipy.spatial import Delaunay, cKDTree

from lmu_assets import find_foxcook


def plan(pos):
    """Plan coordinates of EGO positions (or directions)."""
    return np.stack([pos[..., 0], -pos[..., 2]], axis=-1)


def world(xy, y):
    """EGO positions of plan points at heights `y`."""
    return np.stack([xy[..., 0], np.broadcast_to(y, xy.shape[:-1]), -xy[..., 1]], axis=-1)


def smoothstep(x, low=0.0, high=1.0):
    t = np.clip((np.asarray(x, float) - low) / (high - low), 0.0, 1.0)
    return t * t * t * (t * (6 * t - 15) + 10)


class Path:
    """A plan curve sampled every `step` metres, with (s, lateral) coordinates."""

    def __init__(self, points, step=0.25, closed=False):
        points = np.asarray(points, float)
        self.closed = closed
        if closed:
            points = np.vstack([points, points[:1]])
        arc = np.concatenate([[0.0], np.cumsum(np.linalg.norm(np.diff(points, axis=0), axis=1))])
        self.length = arc[-1]
        count = max(2, round(self.length / step))
        self.s = np.linspace(0, self.length, count + 1)
        if closed:
            self.s = self.s[:-1]
        self.xy = np.column_stack([np.interp(self.s, arc, points[:, k]) for k in range(2)])
        if closed:
            forward = np.roll(self.xy, -1, axis=0) - np.roll(self.xy, 1, axis=0)
        else:
            forward = np.gradient(self.xy, axis=0)
        self.forward = forward / np.linalg.norm(forward, axis=1, keepdims=True)
        self.right = np.column_stack([self.forward[:, 1], -self.forward[:, 0]])
        self.tree = cKDTree(self.xy)

    def _at(self, values, s):
        s = np.asarray(s, float)
        if self.closed:
            return np.stack([np.interp(s, self.s, values[:, k], period=self.length) for k in range(2)], axis=-1)
        return np.stack([np.interp(s, self.s, values[:, k]) for k in range(2)], axis=-1)

    def frame(self, s):
        """(points, forward, right) at arc positions."""
        forward = self._at(self.forward, s)
        forward = forward / np.linalg.norm(forward, axis=-1, keepdims=True)
        xy = self._at(self.xy, s)
        if not self.closed:  # straight on past the ends
            s = np.asarray(s, float)
            xy = xy + forward * (np.minimum(s, 0) + np.maximum(s - self.length, 0))[..., None]
        return xy, forward, np.stack([forward[..., 1], -forward[..., 0]], axis=-1)

    def offset(self, s, lateral):
        xy, _, right = self.frame(s)
        return xy + right * np.asarray(lateral, float)[..., None]

    def project(self, xy):
        """(s, lateral) of plan points, on the nearest sample's tangent."""
        _, nearest = self.tree.query(xy)
        delta = xy - self.xy[nearest]
        along = (delta * self.forward[nearest]).sum(axis=1)
        limit = self.s[1] - self.s[0]
        if not self.closed:
            inner = (nearest > 0) & (nearest < len(self.s) - 1)
            along = np.where(inner, np.clip(along, -limit, limit), along)
        return self.s[nearest] + along, (delta * self.right[nearest]).sum(axis=1)


def corner(turn, radius, blend):
    """Unit-start corner of `turn` radians (left positive): curvature ramps over `blend`
    metres to 1/radius and back. Returns its points and tangent length."""
    angle = abs(turn)
    arc = radius * angle - blend
    if arc < 0:
        raise ValueError(f"a {blend} m blend is too long for {math.degrees(angle):.0f} degrees at r{radius}")
    total = arc + 2 * blend
    count = max(200, int(total / 0.05))
    s = np.linspace(0, total, count + 1)
    curvature = np.minimum(1, np.minimum(s, total - s) / blend) / radius
    mid = (curvature[1:] + curvature[:-1]) / 2 * np.diff(s)
    heading = np.concatenate([[0.0], np.cumsum(mid)])
    heading *= angle / heading[-1]
    half = (heading[1:] + heading[:-1]) / 2
    points = np.vstack([[0, 0], np.cumsum(np.column_stack([np.cos(half), np.sin(half)]) * np.diff(s)[:, None], axis=0)])
    # Both tangents meet at (tangent, 0).
    tangent = points[-1, 0] - points[-1, 1] / math.tan(angle)
    if turn < 0:
        points[:, 1] *= -1
    return points, tangent


def filleted(vertices, radii, blends):
    """Points of straight lines between `vertices` whose corners are rounded to `radii`
    with linear curvature ramps of `blends` metres."""
    vertices = np.asarray(vertices, float)
    out, used = [vertices[0]], 0.0
    for i, (radius, blend) in enumerate(zip(radii, blends), start=1):
        before, after = vertices[i] - vertices[i - 1], vertices[i + 1] - vertices[i]
        length = np.linalg.norm(before)
        before, after = before / length, after / np.linalg.norm(after)
        turn = math.atan2(before[0] * after[1] - before[1] * after[0], before @ after)
        points, tangent = corner(turn, radius, blend)
        if used + tangent > length:
            raise ValueError(f"corners {i - 1} and {i} overlap by {used + tangent - length:.2f} m")
        rotate = np.array([before, [-before[1], before[0]]])
        out.extend(vertices[i] - before * tangent + points @ rotate)
        used = tangent
    out.append(vertices[-1])
    return np.array(out)


def curve(knots):
    """Monotone interpolation through {s: value}, constant beyond the ends."""
    s = np.array(sorted(knots), float)
    values = np.array([knots[k] for k in sorted(knots)], float)
    f = PchipInterpolator(s, values)
    return lambda x: f(np.clip(x, s[0], s[-1]))


# --------------------------------------------------------------------------- heights

class Heights:
    """Heights on a plan grid."""

    def __init__(self, box, step=0.5):
        self.x0, self.y0, x1, y1 = box
        self.step = step
        self.shape = int(round((y1 - self.y0) / step)) + 1, int(round((x1 - self.x0) / step)) + 1
        self.grid = np.full(self.shape, np.nan)

    def points(self):
        rows, columns = np.indices(self.shape)
        return np.stack([self.x0 + columns * self.step, self.y0 + rows * self.step], axis=-1)

    def add(self, pos, tris):
        """Rasterises EGO triangles; the highest surface wins."""
        p = np.column_stack([plan(pos), pos[:, 1]])[tris]
        g = (p[:, :, :2] - [self.x0, self.y0]) / self.step
        low = np.maximum(np.ceil(g.min(axis=1) - 1e-6), 0).astype(int)
        high = np.minimum(np.floor(g.max(axis=1) + 1e-6), [self.shape[1] - 1, self.shape[0] - 1]).astype(int)
        for t in np.flatnonzero((high >= low).all(axis=1)):
            (ax, ay), (bx, by), (cx, cy) = g[t]
            det = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay)
            if abs(det) < 1e-9:
                continue
            x = np.arange(low[t, 0], high[t, 0] + 1) - ax
            y = (np.arange(low[t, 1], high[t, 1] + 1) - ay)[:, None]
            u = (x * (cy - ay) - (cx - ax) * y) / det
            v = ((bx - ax) * y - x * (by - ay)) / det
            inside = (u >= -1e-6) & (v >= -1e-6) & (u + v <= 1 + 1e-6)
            height = p[t, 0, 2] + u * (p[t, 1, 2] - p[t, 0, 2]) + v * (p[t, 2, 2] - p[t, 0, 2])
            cells = self.grid[low[t, 1]:high[t, 1] + 1, low[t, 0]:high[t, 0] + 1]
            cells[inside] = np.fmax(cells[inside], height[inside])

    def fill(self):
        """Cells no triangle covers take the nearest height."""
        empty = np.isnan(self.grid)
        if empty.any():
            index = distance_transform_edt(empty, return_distances=False, return_indices=True)
            self.grid = self.grid[tuple(index)]

    def at(self, xy, grid=None):
        xy = np.asarray(xy, float)
        coords = [(xy[..., 1] - self.y0) / self.step, (xy[..., 0] - self.x0) / self.step]
        return map_coordinates(self.grid if grid is None else grid, coords, order=1, mode="nearest")

    def normals(self, xy, reach=0.75):
        dx = (self.at(xy + [reach, 0]) - self.at(xy - [reach, 0])) / (2 * reach)
        dy = (self.at(xy + [0, reach]) - self.at(xy - [0, reach])) / (2 * reach)
        n = np.stack([-dx, np.ones_like(dx), dy], axis=-1)
        return n / np.linalg.norm(n, axis=-1, keepdims=True)


def blend_heights(heights, fixed, free):
    """Moves the cells of `free` so that the relief stays but meets the heights of `fixed`
    ({cell: height}, NaN elsewhere): the change is a membrane, zero outside `free`."""
    change = np.zeros(heights.shape)
    known = ~np.isnan(fixed)
    change[known] = fixed[known] - heights.grid[known]
    unknown = free & ~known
    index = np.full(heights.shape, -1)
    index[unknown] = np.arange(unknown.sum())
    rows, columns = np.nonzero(unknown)
    count, entries, rhs = len(rows), [], np.zeros(len(rows))
    diagonal = np.zeros(count)
    for dr, dc in ((1, 0), (-1, 0), (0, 1), (0, -1)):
        r, c = rows + dr, columns + dc
        ok = (r >= 0) & (r < heights.shape[0]) & (c >= 0) & (c < heights.shape[1])
        diagonal[ok] += 1
        k = np.flatnonzero(ok)
        neighbour = index[r[ok], c[ok]]
        inner = neighbour >= 0
        entries.append((k[inner], neighbour[inner]))
        np.add.at(rhs, k[~inner], change[r[ok], c[ok]][~inner])
    i = np.concatenate([e[0] for e in entries] + [np.arange(count)])
    j = np.concatenate([e[1] for e in entries] + [np.arange(count)])
    data = np.concatenate([-np.ones(sum(len(e[0]) for e in entries)), diagonal])
    change[unknown] = spsolve(coo_matrix((data, (i, j)), shape=(count, count)).tocsc(), rhs)
    heights.grid = heights.grid + change


class Relief:
    """Heights of ground anywhere on the track, rasterised tile by tile when asked for."""

    TILE = 64.0

    def __init__(self, parts):
        self.parts = [(p.pos, p.tris, plan(p.pos[p.tris].mean(axis=1))) for p in parts]
        self.tiles = {}

    def _tile(self, key):
        if key not in self.tiles:
            low = np.array(key) * self.TILE
            tile = Heights((*(low - 2), *(low + self.TILE + 2)))
            for pos, tris, middle in self.parts:
                near = (np.abs(middle - low - self.TILE / 2) < self.TILE / 2 + 12).all(axis=1)
                if near.any():
                    tile.add(pos, tris[near])
            tile.fill()
            self.tiles[key] = tile
        return self.tiles[key]

    def _each(self, xy, method):
        cells = np.floor(xy / self.TILE).astype(int)
        out = None
        for key in np.unique(cells, axis=0):
            mask = (cells == key).all(axis=1)
            values = getattr(self._tile(tuple(key.tolist())), method)(xy[mask])
            if out is None:
                out = np.zeros((len(xy), *values.shape[1:]))
            out[mask] = values
        return out

    def at(self, xy):
        return self._each(xy, "at")

    def normals(self, xy):
        return self._each(xy, "normals")


# --------------------------------------------------------------------------- cutting and filling

def weld(pos, digits=3):
    """(unique positions, index of each input position in them)."""
    _, first, inverse = np.unique(np.round(pos * 10 ** digits).astype(np.int64), axis=0, return_index=True,
                                  return_inverse=True)
    return pos[first], inverse.reshape(-1)


def triangulate(polygon, spacing, keep):
    """(points, triangles, splits) filling `polygon`: its own vertices, interior points
    `spacing(xy)` metres apart and the points `keep`. A border edge the triangles cannot
    follow is halved: `splits` lists (point, end, end) indices, in order."""
    rings = [np.asarray(polygon.exterior.coords)[:-1]] + [np.asarray(r.coords)[:-1] for r in polygon.interiors]
    x0, y0, x1, y1 = polygon.bounds
    # Nested triangular lattices: the finest everywhere, thinned to the wanted spacing.
    lattice, rank = [], []
    for j, y in enumerate(np.arange(y0, y1 + 1, math.sqrt(3) / 2)):
        x = np.arange(x0 + (j % 2) / 2, x1 + 1, 1.0)
        k = np.arange(len(x))
        lattice.append(np.column_stack([x, np.full(len(x), y)]))
        rank.append(np.where((j % 2 == 0) & ((k + (j // 2) % 2) % 2 == 0), 2, 1))
    lattice, rank = np.vstack(lattice), np.concatenate(rank)
    inside = shapely.contains_xy(polygon, lattice[:, 0], lattice[:, 1])
    lattice, rank = lattice[inside], rank[inside]
    inner = lattice[rank >= np.minimum(np.floor(spacing(lattice) + 1e-6), 2)]
    keep = keep[shapely.contains_xy(polygon, keep[:, 0], keep[:, 1])]
    gap, _ = cKDTree(keep).query(inner)
    inner = np.vstack([inner[gap > 0.6], keep])
    points, start, edges = [], 0, []
    for ring in rings:
        ids = np.arange(start, start + len(ring))
        edges += list(zip(ids, np.roll(ids, -1)))
        points += list(ring)
        start += len(ring)
    # An edge is Delaunay when no other point lies in the circle over it.
    ends = np.array(points)[np.array(edges)]
    centre, half = ends.mean(axis=1), np.linalg.norm(ends[:, 1] - ends[:, 0], axis=1) / 2
    tree, drop = cKDTree(inner), np.zeros(len(inner), bool)
    for hits in tree.query_ball_point(centre, np.maximum(half * 1.02, 0.35)):
        drop[hits] = True
    inner, splits = inner[~drop], []
    for _ in range(12):
        cloud = np.vstack([np.array(points), inner])
        tris = Delaunay(cloud).simplices
        have = set(map(tuple, np.sort(np.concatenate([tris[:, [0, 1]], tris[:, [1, 2]], tris[:, [2, 0]]]),
                                      axis=1).tolist()))
        lost = {e for e in edges if (min(e), max(e)) not in have}
        if not lost:
            break
        again = []
        for p, q in edges:
            if (p, q) in lost:
                points.append((points[p] + points[q]) / 2)
                splits.append((len(points) - 1, p, q))
                again += [(p, len(points) - 1), (len(points) - 1, q)]
            else:
                again.append((p, q))
        edges = again
    else:
        raise ValueError(f"{len(lost)} border edges cannot be triangulated")
    a, b, c = (cloud[tris[:, k]] for k in range(3))
    area = (b[:, 0] - a[:, 0]) * (c[:, 1] - a[:, 1]) - (c[:, 0] - a[:, 0]) * (b[:, 1] - a[:, 1])
    tris = np.where((area < 0)[:, None], tris[:, ::-1], tris)
    middle = cloud[tris].mean(axis=1)
    return cloud, tris[(np.abs(area) > 1e-5) & shapely.contains_xy(polygon, middle[:, 0], middle[:, 1])], splits


def strip(count_s, count_l):
    """Triangles of a (rows along s) x (columns left to right) grid, facing up."""
    i, j = np.meshgrid(np.arange(count_s - 1), np.arange(count_l - 1), indexing="ij")
    a = (i * count_l + j).ravel()
    b, c, d = a + 1, a + count_l, a + count_l + 1
    return np.vstack([np.column_stack([a, b, d]), np.column_stack([a, d, c])])


def zipper(first, second, lateral_first, lateral_second):
    """Triangles between two rows of vertex indices ordered left to right."""
    i, j, out = 0, 0, []
    while i < len(first) - 1 or j < len(second) - 1:
        take_first = j == len(second) - 1 or (i < len(first) - 1 and lateral_first[i + 1] <= lateral_second[j + 1])
        if take_first:
            out.append((first[i], first[i + 1], second[j]))
            i += 1
        else:
            out.append((first[i], second[j + 1], second[j]))
            j += 1
    return np.array(out)


# --------------------------------------------------------------------------- placed models

def chain(line, pitch, height):
    """Matrices of barrier pieces `pitch` metres long set end to end along plan points
    `line`. A piece starts at its origin, runs along its local X and faces its +Z, which is
    to the right of `line`; `height(xy)` is the ground."""
    line = np.asarray(line, float)
    arc = np.concatenate([[0.0], np.cumsum(np.linalg.norm(np.diff(line, axis=0), axis=1))])
    fine = np.arange(0, arc[-1], 0.05)
    points = np.column_stack([np.interp(fine, arc, line[:, k]) for k in range(2)])
    joints, at = [points[0]], 0
    while True:
        ahead = np.flatnonzero(np.linalg.norm(points[at:at + 400] - joints[-1], axis=1) >= pitch)
        if not len(ahead):
            break
        at += ahead[0]
        joints.append(points[at])
    joints = np.array(joints)
    y = height(joints)
    return [placed(p, q - p, yp, (yq - yp) / pitch) for p, q, yp, yq in zip(joints, joints[1:], y, y[1:])]


def placed(xy, along, y, slope):
    """Matrix of a model at plan point `xy` whose local X points along `along`."""
    along = np.asarray(along, float) / np.linalg.norm(along)
    x = np.array([along[0], slope, -along[1]])
    x /= np.linalg.norm(x)
    z = np.array([along[1], 0.0, along[0]])
    matrix = np.eye(4)
    matrix[0, :3], matrix[1, :3], matrix[2, :3] = x, np.cross(z, x), z
    matrix[3, :3] = xy[0], y, -xy[1]
    return matrix


def turned(matrix, angle):
    """A model's matrix with its axes turned `angle` radians counter-clockwise in plan."""
    out = matrix.copy()
    x, y = matrix[:3, 0], -matrix[:3, 2]
    c, s = math.cos(angle), math.sin(angle)
    out[:3, 0], out[:3, 2] = c * x - s * y, -(s * x + c * y)
    return out


# --------------------------------------------------------------------------- ground maps

def value_noise(xy, wavelength, seed):
    """Smooth noise of plan points, about -1..1."""
    random = np.random.default_rng(seed)
    table = random.standard_normal((256, 256))
    table = gaussian_filter(table, 0.8, mode="wrap")
    table /= table.std() * 2
    at = (xy / wavelength) % 256
    return map_coordinates(table, [at[..., 1], at[..., 0]], order=1, mode="grid-wrap")


class GroundMap:
    """A window of the splat or macro map in plan coordinates."""

    def __init__(self, image, metres_per_uv, box):
        self.size = image.shape[0]
        self.pixel = metres_per_uv / self.size
        self.image = image
        half = self.size / 2
        self.columns = slice(max(0, math.floor(box[0] / self.pixel + half)), math.ceil(box[2] / self.pixel + half))
        self.rows = slice(max(0, math.floor(-box[3] / self.pixel + half)), math.ceil(-box[1] / self.pixel + half))
        rows, columns = np.mgrid[self.rows, self.columns]
        self.xy = np.stack([(columns + 0.5 - half) * self.pixel, -(rows + 0.5 - half) * self.pixel], axis=-1)

    @property
    def window(self):
        return self.image[self.rows, self.columns]

    def sample(self, xy):
        half = self.size / 2
        at = [-xy[..., 1] / self.pixel + half - 0.5, xy[..., 0] / self.pixel + half - 0.5]
        return np.stack([map_coordinates(self.image[..., k], at, order=1, mode="nearest")
                         for k in range(self.image.shape[2])], axis=-1)


def quilt(xy, centres, radius, seed):
    """For every plan point, where in the patches around `centres` to take its texel from:
    a jittered grid of patches whose seams wander, so that no edge or repeat shows."""
    random = np.random.default_rng(seed)
    pitch = radius * 1.1
    low = xy.reshape(-1, 2).min(axis=0) - pitch
    cell = np.floor((xy - low) / pitch).astype(int)
    count = cell.reshape(-1, 2).max(axis=0) + 3
    jitter = random.uniform(-0.25, 0.25, (*count, 2)) * pitch
    pick = random.integers(len(centres), size=count)
    turn = random.integers(4, size=count)
    noise = value_noise(xy, 0.9, seed + 1) * 0.28 * pitch
    best, out = np.full(xy.shape[:-1], np.inf), np.zeros(xy.shape)
    for dx in (-1, 0, 1):
        for dy in (-1, 0, 1):
            key = np.clip(cell + [dx, dy], 0, count - 1)
            i, j = key[..., 0], key[..., 1]
            delta = xy - (low + (key + 0.5) * pitch + jitter[i, j])
            distance = np.linalg.norm(delta, axis=-1) + noise * np.where((i + j) % 2, 1, -1)
            nearer = distance < best
            best = np.where(nearer, distance, best)
            quarter = turn[i, j] * math.pi / 2
            c, s = np.rint(np.cos(quarter)), np.rint(np.sin(quarter))
            rotated = np.stack([c * delta[..., 0] - s * delta[..., 1], s * delta[..., 0] + c * delta[..., 1]], axis=-1)
            limit = radius / np.maximum(np.linalg.norm(rotated, axis=-1, keepdims=True), radius)
            out = np.where(nearer[..., None], centres[pick[i, j]] + rotated * limit, out)
    return out


def write_bc7(path, rgba):
    """Replaces a DDS file with a float RGBA image, BC7 with a full mip chain."""
    path, folder = File(path), File(tempfile.mkdtemp(prefix="f1_rework_"))
    png = folder / f"{path.stem}.png"
    Image.fromarray((np.clip(rgba, 0, 1) * 255 + 0.5).astype(np.uint8), "RGBA").save(png)
    result = subprocess.run([str(find_foxcook()), "texture", "--out", str(folder), "--format", "BC7_UNORM", str(png)],
                            capture_output=True, text=True)
    if result.returncode:
        raise RuntimeError(f"FoxCook failed for {path}:\n{result.stdout}{result.stderr}")
    shutil.move(folder / f"{path.stem}.dds", path)
    shutil.rmtree(folder, ignore_errors=True)
