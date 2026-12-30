"""Fetch IGN France LiDAR HD (0.5m MNT, 0.5m MNS, classified COPC LAZ), 20cm BD ORTHO,
and BD TOPO V3 buildings/roads/vegetation for Nice, France into Cache/Geo/Nice/ign/.

All endpoints are IGN France Geoplateforme open data (Licence Ouverte / Etalab 2.0, no API key).
"""

from __future__ import annotations

import json
import sys
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

import numpy as np
import requests

sys.path.insert(0, str(Path(__file__).resolve().parent))
from geo_common import (
    CACHE_ROOT,
    CORE_E_MAX,
    CORE_E_MIN,
    CORE_N_MAX,
    CORE_N_MIN,
    NiceFrame,
)

IGN_CACHE = CACHE_ROOT / "ign"
WFS_URL = "https://data.geopf.fr/wfs/ows"
WMS_URL = "https://data.geopf.fr/wms-r/wms"


def download_file(url: str, dest: Path, timeout: int = 120, min_bytes: int = 1000) -> Path:
    dest.parent.mkdir(parents=True, exist_ok=True)
    if dest.exists() and dest.stat().st_size >= min_bytes:
        return dest
    tmp = dest.with_suffix(dest.suffix + ".part")
    with requests.get(url, stream=True, timeout=timeout) as r:
        r.raise_for_status()
        with open(tmp, "wb") as f:
            for chunk in r.iter_content(chunk_size=1 << 18):
                if chunk:
                    f.write(chunk)
    if tmp.stat().st_size < min_bytes:
        txt = tmp.read_text(errors="replace")[:300]
        tmp.unlink(missing_ok=True)
        raise RuntimeError(f"Download too small for {dest.name}: {txt}")
    tmp.replace(dest)
    return dest


def fetch_wfs_all(type_name: str, bbox_l93: tuple[float, float, float, float], out_path: Path) -> dict:
    if out_path.exists() and out_path.stat().st_size > 100:
        return json.loads(out_path.read_text(encoding="utf-8"))
    out_path.parent.mkdir(parents=True, exist_ok=True)
    x0, y0, x1, y1 = bbox_l93
    all_features = []
    start = 0
    page = 1000
    while True:
        params = {
            "service": "WFS",
            "version": "2.0.0",
            "request": "GetFeature",
            "typeNames": type_name,
            "outputFormat": "application/json",
            "srsName": "EPSG:2154",
            "count": page,
            "startIndex": start,
            "BBOX": f"{x0:.1f},{y0:.1f},{x1:.1f},{y1:.1f},EPSG:2154",
        }
        r = requests.get(WFS_URL, params=params, timeout=60)
        r.raise_for_status()
        data = r.json()
        feats = data.get("features", [])
        all_features.extend(feats)
        if len(feats) < page:
            break
        start += page
    fc = {"type": "FeatureCollection", "features": all_features}
    out_path.write_text(json.dumps(fc), encoding="utf-8")
    return fc


def main(download_copc: bool = True) -> None:
    frame = NiceFrame()
    # Compute Lambert-93 bounding box covering the Nice core + 250 m margin
    corners_e = np.array([CORE_E_MIN - 250, CORE_E_MAX + 250, CORE_E_MIN - 250, CORE_E_MAX + 250])
    corners_n = np.array([CORE_N_MIN - 250, CORE_N_MIN - 250, CORE_N_MAX + 250, CORE_N_MAX + 250])
    cx93, cy93 = frame.enu_to_l93(corners_e, corners_n, 0.0)
    x0, x1 = float(cx93.min()), float(cx93.max())
    y0, y1 = float(cy93.min()), float(cy93.max())
    print(f"Nice core Lambert-93 bbox: X=[{x0:.0f}, {x1:.0f}], Y=[{y0:.0f}, {y1:.0f}]")

    IGN_CACHE.mkdir(parents=True, exist_ok=True)

    # 1. Query LiDAR HD tile metadata
    meta_path = IGN_CACHE / "lidar_metadata.json"
    meta = fetch_wfs_all("IGNF_LIDAR-HD_METADONNEE:metadata", (x0, y0, x1, y1), meta_path)
    tiles = meta["features"]
    print(f"Found {len(tiles)} IGN LiDAR HD 1km tiles covering Nice")

    # 2. Download 0.5m MNT and 0.5m MNS GeoTIFFs for all tiles in parallel
    raster_tasks = []
    for f in tiles:
        p = f["properties"]
        tag = p["coordonnees_nw"]
        if p.get("url_mnt"):
            raster_tasks.append((p["url_mnt"], IGN_CACHE / "mnt" / f"mnt_{tag}.tif"))
        if p.get("url_mns"):
            raster_tasks.append((p["url_mns"], IGN_CACHE / "mns" / f"mns_{tag}.tif"))

    print(f"Downloading {len(raster_tasks)} IGN LiDAR HD 0.5m MNT/MNS GeoTIFFs...")
    with ThreadPoolExecutor(max_workers=6) as pool:
        futs = {pool.submit(download_file, url, dst, 120, 50000): dst for url, dst in raster_tasks}
        for fut in as_completed(futs):
            dst = futs[fut]
            fut.result()
            print(f"  OK {dst.name} ({dst.stat().st_size / 1e6:.1f} MB)")

    # 3. Download 20 cm BD ORTHO HR tiles aligned to 500m x 500m Lambert-93 grid (2500x2500 px each = 0.2m/px!)
    gx0 = int(x0 // 500) * 500
    gy0 = int(y0 // 500) * 500
    gx1 = int(x1 // 500 + 1) * 500
    gy1 = int(y1 // 500 + 1) * 500
    ortho_tasks = []
    for gx in range(gx0, gx1, 500):
        for gy in range(gy0, gy1, 500):
            url = (
                f"{WMS_URL}?SERVICE=WMS&VERSION=1.3.0&REQUEST=GetMap"
                f"&LAYERS=HR.ORTHOIMAGERY.ORTHOPHOTOS&STYLES=&CRS=EPSG:2154"
                f"&BBOX={gx},{gy},{gx+500},{gy+500}&WIDTH=2500&HEIGHT=2500&FORMAT=image/jpeg"
            )
            ortho_tasks.append((url, IGN_CACHE / "ortho" / f"ortho_{gx}_{gy}.jpg"))

    print(f"Downloading {len(ortho_tasks)} IGN BD ORTHO 20cm tiles (2500x2500 px each)...")
    with ThreadPoolExecutor(max_workers=6) as pool:
        futs = {pool.submit(download_file, url, dst, 60, 2000): dst for url, dst in ortho_tasks}
        done = 0
        for fut in as_completed(futs):
            fut.result()
            done += 1
    print(f"  OK all {done} BD ORTHO tiles cached.")

    # 4. Download IGN BD TOPO V3 vectors: buildings, roads, vegetation
    print("Fetching IGN BD TOPO V3 vectors (buildings, roads, vegetation)...")
    for layer, fname in [
        ("BDTOPO_V3:batiment", "bdtopo_buildings.geojson"),
        ("BDTOPO_V3:troncon_de_route", "bdtopo_roads.geojson"),
        ("BDTOPO_V3:zone_de_vegetation", "bdtopo_vegetation.geojson"),
    ]:
        fc = fetch_wfs_all(layer, (x0, y0, x1, y1), IGN_CACHE / fname)
        print(f"  OK {fname}: {len(fc['features'])} features")

    # 5. Download classified LiDAR HD COPC LAZ point clouds for the coastal core tiles
    # (1043-6298, 1044-6298, 1045-6298, 1044-6299, 1045-6299 cover Promenade, Massena, Vieux-Nice, Castle Hill, Port Lympia!)
    if download_copc:
        core_tags = {"1043-6298", "1044-6298", "1045-6298", "1043-6299", "1044-6299", "1045-6299"}
        copc_tasks = []
        for f in tiles:
            p = f["properties"]
            tag = p["coordonnees_nw"]
            if tag in core_tags and p.get("url_npl"):
                copc_tasks.append((p["url_npl"], IGN_CACHE / "copc" / f"lidar_{tag}.copc.laz"))
        print(f"Downloading {len(copc_tasks)} classified IGN LiDAR HD COPC LAZ point clouds for Nice core...")
        with ThreadPoolExecutor(max_workers=3) as pool:
            futs = {pool.submit(download_file, url, dst, 300, 100000): dst for url, dst in copc_tasks}
            for fut in as_completed(futs):
                dst = futs[fut]
                fut.result()
                print(f"  OK {dst.name} ({dst.stat().st_size / 1e6:.1f} MB)")

    print("IGN Nice fetch complete!")


if __name__ == "__main__":
    no_copc = "--no-copc" in sys.argv
    main(download_copc=not no_copc)
