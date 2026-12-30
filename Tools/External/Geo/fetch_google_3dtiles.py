"""Traverse and download Google Photorealistic 3D Tiles for Nice, France.

Uses a single root tileset request (1 session), parallel BFS for sub-tileset JSONs,
and 3-tier concentric LOD with strict 3D Tiles REPLACE semantics:
- Hero Waterfront & Old Town (Promenade des Anglais, Place Massena, Vieux-Nice,
  Castle Hill, Quai Rauba Capeu, Port Lympia): finest leaf detail (--hero-ge 2.1 m).
- City Core (2.5 km x 1.75 km Nice urban area): high detail (--core-ge 4.5 m).
- Riviera Backdrop (6.4 km x 4.2 km Mont Boron, Cimiez hills, coastal sweep):
  medium detail (--backdrop-ge 33.0 m).

Caches raw GLBs in Cache/Geo/Nice/google/tiles/ for instant rebuilds.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

import numpy as np
import requests

sys.path.insert(0, str(Path(__file__).resolve().parent))
from geo_common import (
    BACKDROP_E_MAX,
    BACKDROP_E_MIN,
    BACKDROP_N_MAX,
    BACKDROP_N_MIN,
    CACHE_ROOT,
    CORE_E_MAX,
    CORE_E_MIN,
    CORE_N_MAX,
    CORE_N_MIN,
    NiceFrame,
    load_env_key,
)

GOOGLE_CACHE = CACHE_ROOT / "google"
BASE_URL = "https://tile.googleapis.com"

HERO_E_MIN, HERO_E_MAX = -700.0, 950.0
HERO_N_MIN, HERO_N_MAX = -350.0, 450.0


def obb_enu_aabb(box: list[float], frame: NiceFrame) -> tuple[np.ndarray, np.ndarray]:
    c = np.array(box[0:3], dtype=np.float64)
    H = np.array([box[3:6], box[6:9], box[9:12]], dtype=np.float64)
    c_enu = frame.ecef_to_enu(c)
    H_enu = H @ frame.R_ecef_to_enu.T
    half = np.abs(H_enu).sum(axis=0)
    return c_enu - half, c_enu + half


def obb_intersects_enu_aabb(box: list[float], frame: NiceFrame, bmin: np.ndarray, bmax: np.ndarray) -> bool:
    tmin, tmax = obb_enu_aabb(box, frame)
    if np.any(tmax < bmin) or np.any(tmin > bmax):
        return False
    xs = [bmin[0], bmax[0]]
    ys = [bmin[1], bmax[1]]
    zs = [bmin[2], bmax[2]]
    corners_enu = np.array([[x, y, z] for x in xs for y in ys for z in zs], dtype=np.float64)
    corners_ecef = frame.enu_to_ecef(corners_enu)
    c = np.array(box[0:3], dtype=np.float64)
    d = corners_ecef - c
    for i in range(3):
        axis = np.array(box[3 + i * 3:6 + i * 3], dtype=np.float64)
        l2 = float(np.dot(axis, axis))
        if l2 <= 1e-12:
            continue
        proj = (d @ axis) / l2
        if proj.max() < -1.001 or proj.min() > 1.001:
            return False
    return True


class GoogleTilesClient:
    def __init__(self, api_key: str):
        self.api_key = api_key
        self.session_token: str | None = None
        self._local = threading.local()
        self._lock = threading.Lock()
        self.json_requests = 0

    def _sess(self) -> requests.Session:
        s = getattr(self._local, "sess", None)
        if s is None:
            s = requests.Session()
            self._local.sess = s
        return s

    def build_url(self, uri: str) -> str:
        url = uri if uri.startswith("http") else (BASE_URL + uri)
        if "session=" in url and not self.session_token:
            with self._lock:
                if not self.session_token:
                    self.session_token = url.split("session=")[1].split("&")[0]
        sep = "&" if "?" in url else "?"
        if "key=" not in url:
            url += f"{sep}key={self.api_key}"
            sep = "&"
        if self.session_token and "session=" not in url:
            url += f"{sep}session={self.session_token}"
        return url

    def fetch_json(self, uri: str) -> dict:
        url = self.build_url(uri)
        for attempt in range(4):
            try:
                r = self._sess().get(url, timeout=30)
                r.raise_for_status()
                with self._lock:
                    self.json_requests += 1
                return r.json()
            except Exception:
                if attempt == 3:
                    raise
                time.sleep(0.5 * (attempt + 1))
        raise RuntimeError("unreachable")

    def download_glb(self, uri: str, dest: Path) -> int:
        if dest.exists() and dest.stat().st_size > 100:
            return dest.stat().st_size
        url = self.build_url(uri)
        for attempt in range(4):
            try:
                r = self._sess().get(url, timeout=45)
                r.raise_for_status()
                dest.parent.mkdir(parents=True, exist_ok=True)
                tmp = dest.with_suffix(".glb.part")
                tmp.write_bytes(r.content)
                tmp.replace(dest)
                return len(r.content)
            except Exception:
                if attempt == 3:
                    raise
                time.sleep(0.5 * (attempt + 1))
        raise RuntimeError("unreachable")


def traverse_tiles(client: GoogleTilesClient, frame: NiceFrame, args: argparse.Namespace) -> list[dict]:
    hero_min = np.array([HERO_E_MIN, HERO_N_MIN, -100.0], dtype=np.float64)
    hero_max = np.array([HERO_E_MAX, HERO_N_MAX, 400.0], dtype=np.float64)
    core_min = np.array([CORE_E_MIN, CORE_N_MIN, -100.0], dtype=np.float64)
    core_max = np.array([CORE_E_MAX, CORE_N_MAX, 500.0], dtype=np.float64)
    back_min = np.array([BACKDROP_E_MIN, BACKDROP_N_MIN, -150.0], dtype=np.float64)
    back_max = np.array([BACKDROP_E_MAX, BACKDROP_N_MAX, 800.0], dtype=np.float64)

    print("Fetching Google 3D Tiles root.json...", flush=True)
    root_doc = client.fetch_json("/v1/3dtiles/root.json")

    selected: list[dict] = []
    seen_uris: set[str] = set()
    frontier: list[tuple[dict, int]] = [(root_doc["root"], 0)]

    with ThreadPoolExecutor(max_workers=args.workers) as pool:
        while frontier:
            pending_jsons: list[tuple[str, int]] = []

            def process_node(node: dict, depth: int) -> None:
                bv = node.get("boundingVolume", {})
                box = bv.get("box")
                if box is not None:
                    if not obb_intersects_enu_aabb(box, frame, back_min, back_max):
                        return
                    in_hero = obb_intersects_enu_aabb(box, frame, hero_min, hero_max)
                    in_core = in_hero or obb_intersects_enu_aabb(box, frame, core_min, core_max)
                else:
                    in_hero = True
                    in_core = True

                uri = node.get("content", {}).get("uri", "")
                if "session=" in uri and not client.session_token:
                    client.session_token = uri.split("session=")[1].split("&")[0]

                if uri and ".json" in uri:
                    pending_jsons.append((uri, depth + 1))
                    return

                ge = float(node.get("geometricError", 1e9))
                children = node.get("children", [])
                if in_hero:
                    tier, target_ge = "hero", args.hero_ge
                elif in_core:
                    tier, target_ge = "core", args.core_ge
                else:
                    tier, target_ge = "backdrop", args.backdrop_ge

                has_glb = bool(uri and ".glb" in uri)
                should_refine = bool(children) and (ge > target_ge or not has_glb)
                if should_refine:
                    for ch in children:
                        cbv = ch.get("boundingVolume", {}).get("box")
                        if cbv is None or obb_intersects_enu_aabb(cbv, frame, back_min, back_max):
                            process_node(ch, depth + 1)
                    return

                if has_glb and ge <= max(args.backdrop_ge * 2.0, 65.0):
                    base_path = uri.split("?")[0]
                    if base_path in seen_uris:
                        return
                    seen_uris.add(base_path)
                    tmin, tmax = obb_enu_aabb(box, frame) if box is not None else (np.zeros(3), np.zeros(3))
                    tid = hashlib.sha1(base_path.encode("utf-8")).hexdigest()[:16]
                    selected.append({
                        "id": tid,
                        "uri": uri,
                        "tier": tier,
                        "ge": ge,
                        "depth": depth,
                        "enu_min": [round(float(x), 2) for x in tmin],
                        "enu_max": [round(float(x), 2) for x in tmax],
                    })

            for node, depth in frontier:
                process_node(node, depth)

            frontier = []
            if pending_jsons:
                print(f"  Fetching {len(pending_jsons)} sub-tileset JSONs (selected so far: {len(selected)})...", flush=True)
                futs = {pool.submit(client.fetch_json, uri): d for uri, d in pending_jsons}
                for fut in as_completed(futs):
                    d = futs[fut]
                    sub = fut.result()
                    frontier.append((sub["root"], d))

    return selected


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--hero-ge", type=float, default=2.1, help="Max geometricError in Hero waterfront/Old Town (m)")
    ap.add_argument("--core-ge", type=float, default=4.5, help="Max geometricError in 2.5x1.75km Nice Core (m)")
    ap.add_argument("--backdrop-ge", type=float, default=33.0, help="Max geometricError in Riviera backdrop (m)")
    ap.add_argument("--dry-run", action="store_true", help="Only traverse tileset and print counts")
    ap.add_argument("--from-manifest", action="store_true", help="Download GLBs from existing manifest.json")
    ap.add_argument("--workers", type=int, default=24)
    args = ap.parse_args()

    api_key = load_env_key("GOOGLE_MAPS_API_KEY")
    frame = NiceFrame()
    client = GoogleTilesClient(api_key)
    GOOGLE_CACHE.mkdir(parents=True, exist_ok=True)
    manifest_path = GOOGLE_CACHE / "manifest.json"

    if args.from_manifest and manifest_path.exists():
        m = json.loads(manifest_path.read_text(encoding="utf-8"))
        selected = [t for t in m["tiles"] if float(t.get("ge", 1e9)) <= 65.0]
        if len(selected) != len(m["tiles"]):
            m["tiles"] = selected
            manifest_path.write_text(json.dumps(m, indent=1), encoding="utf-8")
        if selected and "session=" not in selected[0]["uri"]:
            root_doc = client.fetch_json("/v1/3dtiles/root.json")
            def _find_sess(n: dict) -> None:
                u = n.get("content", {}).get("uri", "")
                if "session=" in u and not client.session_token:
                    client.session_token = u.split("session=")[1].split("&")[0]
                    return
                for c in n.get("children", []):
                    if not client.session_token:
                        _find_sess(c)
            _find_sess(root_doc["root"])
        print(f"Loaded {len(selected)} tiles from manifest.json (session={bool(client.session_token)})", flush=True)
    else:
        selected = traverse_tiles(client, frame, args)
        by_tier = {k: [t for t in selected if t["tier"] == k] for k in ("hero", "core", "backdrop")}
        print(f"Traversal complete ({client.json_requests} JSON requests):", flush=True)
        for k in ("hero", "core", "backdrop"):
            ges = sorted(set(round(t["ge"], 2) for t in by_tier[k]))
            print(f"  {k:8s}: {len(by_tier[k]):4d} tiles | ge={ges[:8]}", flush=True)
        print(f"  TOTAL:    {len(selected):4d} GLB tiles", flush=True)
        manifest_path.write_text(json.dumps({
            "hero_ge": args.hero_ge,
            "core_ge": args.core_ge,
            "backdrop_ge": args.backdrop_ge,
            "origin": {"lat": frame.lat0, "lon": frame.lon0},
            "tiles": selected,
        }, indent=1), encoding="utf-8")

    if args.dry_run:
        return

    tiles_dir = GOOGLE_CACHE / "tiles"
    tiles_dir.mkdir(parents=True, exist_ok=True)
    print(f"Downloading {len(selected)} GLB tiles with {args.workers} workers...", flush=True)
    total_bytes = 0
    done = 0

    def _dl(tile: dict) -> int:
        dst = tiles_dir / f"{tile['id']}.glb"
        return client.download_glb(tile["uri"], dst)

    with ThreadPoolExecutor(max_workers=args.workers) as pool:
        futs = {pool.submit(_dl, t): t for t in selected}
        for fut in as_completed(futs):
            sz = fut.result()
            total_bytes += sz
            done += 1
            if done % 250 == 0 or done == len(selected):
                print(f"  [{done}/{len(selected)}] {total_bytes / 1e6:.1f} MB downloaded", flush=True)

    print(f"Google 3D Tiles fetch complete! {len(selected)} GLBs ({total_bytes / 1e6:.1f} MB)", flush=True)


if __name__ == "__main__":
    main()
