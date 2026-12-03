"""Fit planar mirrors to a Le Mans Ultimate car's cockpit mirror meshes.

LMU draws its rear-view and side mirrors as MIRROR-material surfaces that show a
live rear render. The engine does the same from the "mirrors" list of a
vehicle.json: each entry is a flat rectangle in vehicle space (+X right, +Z
forward, origin on the ground midway between the axles).

    fit_lmu_mirrors.py <raw_dir> <livery.veh>

Every connected surface of every cockpit mesh that uses the MIRROR material is
fitted with a plane (least squares); its normal faces the rear of the car, the
rectangle's up is the vehicle's up, and its width and height are the surface's
extents along the plane's right and up axes. Curved glass (the centre mirror is
convex) becomes its chord plane. The glass is rarely a rectangle (the centre
mirror is a pill, the side mirrors are rounded and bowed), so each entry also
carries "outline": the convex hull of the surface's points as [right, up] metres
from the rectangle's centre, thinned to the engine's 32-corner limit. Surfaces
are printed as vehicle.json entries: paste the ones that are mirror glass (a mesh
can hold other MIRROR surfaces, such as a display) and tune "resolution" and
"reflectivity".
"""

import argparse
import json
from pathlib import Path

import numpy as np

from import_lmu_vehicle import (read_veh, read_gen, load_meshes, symmetric_wheel_centers,
                                 SKIP_INSTANCES, SKIP_MESH)
from lmu_assets import RawDir, Gmt

COCKPIT_DISTANCE = 1.0  # m: inside the 2 m LODOut of the cockpit instance
MAX_OUTLINE = 32        # k_maxMirrorOutline in MirrorRenderer.h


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
    center = mean + right * (a.max() + a.min()) / 2 + up * (b.max() + b.min()) / 2
    outline = convex_hull(np.stack([a - (a.max() + a.min()) / 2, b - (b.max() + b.min()) / 2], axis=1))
    return center, normal, a.max() - a.min(), b.max() - b.min(), thin(outline, MAX_OUTLINE)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("raw", type=Path)
    ap.add_argument("veh")
    args = ap.parse_args()

    raw = RawDir(args.raw)
    veh = read_veh(raw.find(args.veh))
    gen = raw.find(veh["graphics"])
    gen_string = veh.get("genstring", "")
    # Same body origin as import_lmu_vehicle.py: midway between the axles.
    wheels = symmetric_wheel_centers(load_meshes(raw, read_gen(gen, gen_string, 3.0)))
    z_mid = 0.5 * (wheels["fl"][2] + wheels["rl"][2])
    to_vehicle = np.array([-1.0, 1.0, -1.0])

    entries = []
    for _, mesh_file in read_gen(gen, gen_string, COCKPIT_DISTANCE):
        path = raw.find(mesh_file)
        if path is None or SKIP_MESH.search(mesh_file):
            continue
        gmt = Gmt(path)
        mirror_ids = [i for i, (name, _) in enumerate(gmt.materials) if name.upper() == "MIRROR"]
        if not mirror_ids:
            continue
        pos = (gmt.pos + (gmt.pivot - [0.0, 0.0, z_mid])) * to_vehicle
        tris = gmt.tris[np.isin(gmt.face_mat, mirror_ids)]
        for k, group in enumerate(components(tris.tolist())):
            points = pos[np.unique(tris[group])]
            center, normal, width, height, outline = fit_plane(points)
            entries.append({
                "name": f"{Path(mesh_file).stem}#{k}",
                "position": [round(float(v), 3) for v in center],
                "normal": [round(float(v), 3) for v in normal],
                "size": [round(float(width), 3), round(float(height), 3)],
                "outline": [[round(float(x), 3), round(float(y), 3)] for x, y in outline],
            })
    print(json.dumps(entries))


if __name__ == "__main__":
    main()
