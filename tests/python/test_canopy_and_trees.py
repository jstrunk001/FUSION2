"""End-to-end test of U3 canopy surface options and tree detection/segmentation.

Tests:
  1. canopymodel: /fill, /fill-neighbors, /smooth:3 /fill, and /footprint:0.4
  2. canopymaxima: /method:vlm, /method:highpoints + /mindist, GeoPackage output,
     and /outcrs reprojection on a State Plane feet CHM
  3. treeseg: /method:watershed (segment raster, crown height raster, polygons
     GeoPackage, summary CSV), /method:mcgaughey (fusion/simple/none smoothing,
     12 vertices), and /outcrs reprojection
  4. Optional side-by-side parity comparison against a Lazuli release binary
     when --lazuli <path_to_Lazuli.exe> is passed.

Usage:
    python test_canopy_and_trees.py <bin dir> <work dir> [--lazuli <Lazuli.exe>]
"""
import argparse
import csv
import math
import sqlite3
import struct
import subprocess
import sys
from pathlib import Path

import numpy as np
import rasterio
import rasterio.transform
import rasterio.warp
from rasterio.crs import CRS

UTM = "EPSG:26910"
STATE_PLANE = "EPSG:2286"
FEET = 3937.0 / 1200.0
ORIGIN_X = 500000.0
ORIGIN_Y = 5200100.0

failures = 0


def check(condition, message):
    global failures
    if not condition:
        failures += 1
    print(("  ok    " if condition else "  FAIL  ") + message)


def write_las(path, x, y, z, epsg=UTM):
    scales = [0.001, 0.001, 0.001]
    offsets = [math.floor(float(x.min())), math.floor(float(y.min())), math.floor(float(z.min()))]
    rec = np.dtype([
        ("x", "<i4"), ("y", "<i4"), ("z", "<i4"), ("intensity", "<u2"),
        ("returns", "u1"), ("cls", "u1"), ("angle", "i1"), ("user", "u1"), ("src", "<u2"),
    ])
    pts = np.zeros(len(x), dtype=rec)
    pts["x"] = np.round((x - offsets[0]) / scales[0]).astype("<i4")
    pts["y"] = np.round((y - offsets[1]) / scales[1]).astype("<i4")
    pts["z"] = np.round((z - offsets[2]) / scales[2]).astype("<i4")
    pts["intensity"] = 100
    pts["returns"] = 1 | (1 << 3)
    pts["cls"] = 1
    pts["src"] = 1

    wkt = CRS.from_string(epsg).to_wkt().encode("ascii") + b"\0"
    vlr = struct.pack("<H16sHH32s", 0, b"LASF_Projection", 2112, len(wkt), b"") + wkt
    header = struct.pack(
        "<4sHHIHH8sBB32s32sHHHIIBHI5I",
        b"LASF", 0, 16, 0, 0, 0, b"", 1, 4, b"", b"u3_test", 1, 2026,
        375, 375 + len(vlr), 1, 0, pts.itemsize, len(pts), 0, 0, 0, 0, 0,
    )
    header += struct.pack("<6d", *scales, *offsets)
    header += struct.pack("<6d", float(x.max()), float(x.min()), float(y.max()), float(y.min()), float(z.max()), float(z.min()))
    header += struct.pack("<QQIQ15Q", 0, 0, 0, len(pts), *([0] * 15))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + vlr + pts.tobytes())


def write_chm(path, arr, x0, y0, cell, epsg=UTM, nodata=-9999.0):
    with rasterio.open(
        path, "w", driver="GTiff", height=arr.shape[0], width=arr.shape[1],
        count=1, dtype="float32", crs=epsg, nodata=nodata,
        transform=rasterio.transform.from_origin(x0, y0, cell, cell),
    ) as dst:
        dst.write(arr.astype("float32"), 1)


def read_raster(path):
    with rasterio.open(path) as src:
        return src.read(1), src.nodata, src.transform, src.crs


def gpkg_layer_counts(gpkg_path):
    conn = sqlite3.connect(str(gpkg_path))
    try:
        layers = [row[0] for row in conn.execute("SELECT table_name FROM gpkg_contents").fetchall()]
        counts = {}
        for name in layers:
            counts[name] = conn.execute(f'SELECT COUNT(*) FROM "{name}"').fetchone()[0]
        return counts
    finally:
        conn.close()


def run_tool(cmd, label):
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        print(f"--- {label} failed (rc={res.returncode}) ---\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}")
    return res


def make_synthetic_chm(rows=60, cols=60, cell=1.0):
    arr = np.full((rows, cols), 0.5, dtype="float32")
    crowns = [
        (15, 15, 18.0, 2.2),
        (15, 42, 24.0, 2.4),
        (40, 20, 14.0, 2.0),
        (42, 44, 20.0, 2.1),
    ]
    rr, cc = np.indices((rows, cols), dtype="float32")
    for cr, cc0, peak, slope in crowns:
        d = np.sqrt((rr - cr) ** 2 + (cc - cc0) ** 2) * cell
        arr = np.maximum(arr, peak - slope * d)
    # Add a small nodata corner far from crowns
    arr[54:60, 0:6] = -9999.0
    return arr, crowns


def test_canopymodel(exe_dir, work):
    print("1. canopymodel hole filling, smooth+fill, and pulse footprint")
    # 40 x 40 m point grid at 1 m centers, with:
    # - a single missing cell at (10, 10)
    # - a large missing block at rows 20..34, cols 20..34
    xs, ys, zs = [], [], []
    for r in range(40):
        for c in range(40):
            if r == 10 and c == 10:
                continue
            if 20 <= r <= 34 and 20 <= c <= 34:
                continue
            xs.append(ORIGIN_X + c + 0.5)
            ys.append(ORIGIN_Y - r - 0.5)
            zs.append(10.0 + 0.1 * (r + c))
    las_path = work / "holes.laz"
    write_las(las_path, np.array(xs), np.array(ys), np.array(zs))

    base_tif = work / "cm_base.tif"
    fill_tif = work / "cm_fill.tif"
    sf_tif = work / "cm_smooth_fill.tif"
    fp_tif = work / "cm_footprint.tif"

    check(run_tool([str(exe_dir / "canopymodel.exe"), str(las_path), f"/output:{base_tif}", "/cellsize:1"], "cm_base").returncode == 0, "cm_base exits 0")
    check(run_tool([str(exe_dir / "canopymodel.exe"), str(las_path), f"/output:{fill_tif}", "/cellsize:1", "/fill:5", "/fill-neighbors:6"], "cm_fill").returncode == 0, "cm_fill exits 0")
    check(run_tool([str(exe_dir / "canopymodel.exe"), str(las_path), f"/output:{sf_tif}", "/cellsize:1", "/smooth:3", "/fill:5", "/fill-neighbors:6"], "cm_sf").returncode == 0, "cm_smooth_fill exits 0")
    check(run_tool([str(exe_dir / "canopymodel.exe"), str(las_path), f"/output:{fp_tif}", "/cellsize:1", "/footprint:1.4"], "cm_fp").returncode == 0, "cm_footprint exits 0")

    base, nd, _, _ = read_raster(base_tif)
    fill, _, _, _ = read_raster(fill_tif)
    sf, _, _, _ = read_raster(sf_tif)
    fp, _, _, _ = read_raster(fp_tif)

    # Locate the 1-cell hole and large gap center in raster coordinates
    hole_mask = (base == nd)
    check(hole_mask.sum() == 1 + 15 * 15, f"base CHM has exact expected missing cells ({hole_mask.sum()} == 226)")
    # Find isolated 1-cell hole (surrounded by valid cells)
    iso_r, iso_c = 10, 10
    check(base[iso_r, iso_c] == nd, "isolated hole is nodata in base CHM")
    check(fill[iso_r, iso_c] != nd, "isolated hole is filled by /fill:5")
    check(abs(float(fill[iso_r, iso_c]) - 12.0) < 0.05, f"filled hole value ~12.0 (got {float(fill[iso_r, iso_c]):.4f})")
    # Large gap interior must stay nodata
    check(fill[27, 27] == nd, "center of 15x15 gap stays nodata with /fill:5")
    # Valid cells unchanged by fill-only
    valid_mask = (base != nd)
    check(np.array_equal(base[valid_mask], fill[valid_mask]), "fill-only leaves all originally valid cells unchanged")
    # Smooth+fill fills the same isolated hole from original (unsmoothed) values
    check(sf[iso_r, iso_c] != nd and abs(float(sf[iso_r, iso_c]) - float(fill[iso_r, iso_c])) < 1e-5,
          "smooth+fill reads original grid for hole filling (matches fill-only at hole)")
    # Footprint 1.4 m (radius 0.7 m) reaches neighboring cell centers -> fills the 1-cell hole
    check(fp[iso_r, iso_c] != nd, "footprint:1.4 stamps into neighboring 1-cell hole")
    # Test /fill-neighbors:8 stricter than 6 on a single cell at gap edge
    edge_fill_6 = (fill != nd).sum()
    edge_fill_8_tif = work / "cm_fill8.tif"
    run_tool([str(exe_dir / "canopymodel.exe"), str(las_path), f"/output:{edge_fill_8_tif}", "/cellsize:1", "/fill:5", "/fill-neighbors:8"], "cm_fill8")
    fill8, _, _, _ = read_raster(edge_fill_8_tif)
    check((fill8 != nd).sum() <= edge_fill_6, "/fill-neighbors:8 fills <= cells than /fill-neighbors:6")


def test_canopymaxima(exe_dir, work):
    print("2. canopymaxima methods, GeoPackage output, and /outcrs reprojection")
    arr, crowns = make_synthetic_chm()
    chm_path = work / "chm_utm.tif"
    write_chm(chm_path, arr, ORIGIN_X, ORIGIN_Y, 1.0, UTM)

    vlm_csv = work / "tops_vlm.csv"
    hp_csv = work / "tops_hp.csv"
    hp_gpkg = work / "tops_hp.gpkg"
    direct_gpkg = work / "tops_direct.gpkg"
    check(run_tool([str(exe_dir / "canopymaxima.exe"), str(chm_path), f"/output:{vlm_csv}", "/method:vlm", "/minht:2"], "cm_vlm").returncode == 0, "canopymaxima /method:vlm exits 0")
    check(run_tool([str(exe_dir / "canopymaxima.exe"), str(chm_path), f"/output:{hp_csv}", "/method:highpoints", "/minht:2", "/mindist:5", f"/output-gpkg:{hp_gpkg}"], "cm_hp").returncode == 0, "canopymaxima /method:highpoints exits 0")
    check(run_tool([str(exe_dir / "canopymaxima.exe"), str(chm_path), f"/output:{direct_gpkg}", "/method:highpoints", "/minht:2"], "cm_direct_gpkg").returncode == 0, "canopymaxima /output:*.gpkg exits 0")

    vlm_rows = list(csv.DictReader(vlm_csv.open()))
    hp_rows = list(csv.DictReader(hp_csv.open()))
    check(len(vlm_rows) == 4, f"vlm detected 4 crowns (got {len(vlm_rows)})")
    check(len(hp_rows) == 4, f"highpoints detected 4 crowns (got {len(hp_rows)})")
    counts = gpkg_layer_counts(hp_gpkg)
    check(counts.get("tree_tops") == 4, f"output-gpkg has 4 tree_tops ({counts})")
    check(gpkg_layer_counts(direct_gpkg).get("tree_tops") == 4, "direct /output:*.gpkg has 4 tree_tops")

    # Reprojection test: State Plane feet CHM -> /outcrs:EPSG:26910 vs pre-reprojected CHM
    ft_arr = arr * FEET
    # Compute matching State Plane transform around ORIGIN_X, ORIGIN_Y
    sp_xs, sp_ys = rasterio.warp.transform(UTM, STATE_PLANE, [ORIGIN_X, ORIGIN_X + 60.0], [ORIGIN_Y, ORIGIN_Y - 60.0])
    sp_cell = abs(sp_xs[1] - sp_xs[0]) / 60.0
    sp_chm = work / "chm_sp_ft.tif"
    write_chm(sp_chm, ft_arr, min(sp_xs), max(sp_ys), sp_cell, STATE_PLANE)

    reproj_csv = work / "tops_reproj.csv"
    check(run_tool([str(exe_dir / "canopymaxima.exe"), str(sp_chm), f"/output:{reproj_csv}", "/method:highpoints", "/minht:2", "/mindist:5", f"/outcrs:{UTM}"], "cm_reproj").returncode == 0, "canopymaxima /outcrs exits 0")
    reproj_rows = list(csv.DictReader(reproj_csv.open()))
    check(len(reproj_rows) == 4, f"reprojected State Plane CHM detected 4 crowns (got {len(reproj_rows)})")

    # Compare /outcrs against the same State Plane CHM pre-reprojected with rasterio/gdalwarp (bilinear)
    pre_chm = work / "chm_sp_to_utm_pre.tif"
    with rasterio.open(sp_chm) as src:
        dst_tf, dst_w, dst_h = rasterio.warp.calculate_default_transform(src.crs, UTM, src.width, src.height, *src.bounds)
        dst_arr = np.full((dst_h, dst_w), -9999.0, dtype="float32")
        rasterio.warp.reproject(
            source=rasterio.band(src, 1), destination=dst_arr,
            src_transform=src.transform, src_crs=src.crs, src_nodata=-9999.0,
            dst_transform=dst_tf, dst_crs=UTM, dst_nodata=-9999.0,
            resampling=rasterio.warp.Resampling.bilinear,
        )
        dst_arr = dst_arr / FEET
        with rasterio.open(
            pre_chm, "w", driver="GTiff", height=dst_h, width=dst_w, count=1,
            dtype="float32", crs=UTM, transform=dst_tf, nodata=-9999.0,
        ) as dst:
            dst.write(dst_arr, 1)
    pre_csv = work / "tops_pre_reproj.csv"
    check(run_tool([str(exe_dir / "canopymaxima.exe"), str(pre_chm), f"/output:{pre_csv}", "/method:highpoints", "/minht:2", "/mindist:5"], "cm_pre_reproj").returncode == 0, "canopymaxima on pre-reprojected CHM exits 0")
    pre_rows = list(csv.DictReader(pre_csv.open()))
    check(len(reproj_rows) == len(pre_rows), f"/outcrs count matches pre-reprojected CHM ({len(reproj_rows)} vs {len(pre_rows)})")
    if len(reproj_rows) == len(pre_rows) and len(reproj_rows) > 0:
        heights_a = sorted(float(r["Height"]) for r in reproj_rows)
        heights_b = sorted(float(r["Height"]) for r in pre_rows)
        max_h_diff = max(abs(a - b) for a, b in zip(heights_a, heights_b))
        check(max_h_diff < 0.05, f"/outcrs tree heights match pre-reprojected CHM within 0.05 m (max diff {max_h_diff:.4f} m)")


def test_treeseg(exe_dir, work):
    print("3. treeseg Watershed + McGaughey, height raster, GeoPackage, and /outcrs")
    arr, crowns = make_synthetic_chm()
    chm_path = work / "chm_utm.tif"
    if not chm_path.exists():
        write_chm(chm_path, arr, ORIGIN_X, ORIGIN_Y, 1.0, UTM)

    ws_ras = work / "ws_seg.tif"
    ws_ht = work / "ws_ht.tif"
    ws_gpkg = work / "ws_crowns.gpkg"
    ws_csv = work / "ws_summary.csv"
    check(run_tool([
        str(exe_dir / "treeseg.exe"), str(chm_path), "/method:watershed", "/id-method:highpoints",
        "/minht:2", f"/output-raster:{ws_ras}", f"/output-height-raster:{ws_ht}",
        f"/output-polygons:{ws_gpkg}", f"/output-table:{ws_csv}",
    ], "treeseg_ws").returncode == 0, "treeseg watershed exits 0")

    seg, seg_nd, _, _ = read_raster(ws_ras)
    ht, ht_nd, _, _ = read_raster(ws_ht)
    ws_rows = list(csv.DictReader(ws_csv.open()))
    check(len(ws_rows) == 4, f"watershed CSV has 4 crowns (got {len(ws_rows)})")
    counts = gpkg_layer_counts(ws_gpkg)
    check(counts.get("crowns") == 4 and counts.get("tree_tops") == 4, f"watershed GeoPackage has 4 crowns and 4 tops ({counts})")
    # Check crown height raster matches each crown's MaxHeight
    height_ok = True
    for row in ws_rows:
        tid = int(row["TreeID"])
        max_h = float(row["MaxHeight"])
        mask = (seg == tid)
        if mask.sum() != int(row["PixelCount"]):
            height_ok = False
        if not np.allclose(ht[mask], max_h, atol=0.05):
            height_ok = False
    check(height_ok, "crown height raster and pixel counts match summary CSV")

    # McGaughey across all smooth modes, with non-power-of-two vertices
    for smooth in ("fusion", "simple", "none"):
        mcg_gpkg = work / f"mcg_{smooth}.gpkg"
        mcg_csv = work / f"mcg_{smooth}.csv"
        res = run_tool([
            str(exe_dir / "treeseg.exe"), str(chm_path), "/method:mcgaughey", "/id-method:highpoints",
            "/minht:2", "/mcg-vertices:12", f"/mcg-smooth:{smooth}",
            f"/output-polygons:{mcg_gpkg}", f"/output-table:{mcg_csv}",
        ], f"treeseg_mcg_{smooth}")
        check(res.returncode == 0, f"treeseg mcgaughey ({smooth}, 12 verts) exits 0")
        rows = list(csv.DictReader(mcg_csv.open()))
        areas_ok = len(rows) == 4 and all(float(r["CrownArea"]) > 0 and math.isfinite(float(r["CrownArea"])) for r in rows)
        check(areas_ok, f"mcgaughey ({smooth}) produced 4 crowns with positive finite area")
        check(gpkg_layer_counts(mcg_gpkg).get("crowns") == 4, f"mcgaughey ({smooth}) GeoPackage has 4 crowns")

    # Reprojection on treeseg
    sp_chm = work / "chm_sp_ft.tif"
    if sp_chm.exists():
        rp_ras = work / "ws_reproj.tif"
        rp_csv = work / "ws_reproj.csv"
        res = run_tool([
            str(exe_dir / "treeseg.exe"), str(sp_chm), "/method:watershed", "/id-method:highpoints",
            "/minht:2", f"/outcrs:{UTM}", f"/output-raster:{rp_ras}", f"/output-table:{rp_csv}",
        ], "treeseg_reproj")
        check(res.returncode == 0, "treeseg /outcrs exits 0")
        rp_rows = list(csv.DictReader(rp_csv.open()))
        check(len(rp_rows) == 4, f"treeseg /outcrs detected 4 crowns (got {len(rp_rows)})")


def compare_with_lazuli(exe_dir, work, lazuli_exe):
    print("4. Side-by-side parity check against Lazuli release")
    laz_work = work / "lazuli_parity"
    laz_work.mkdir(parents=True, exist_ok=True)
    # Build a synthetic LAS file with clear tree crowns and a 1-cell hole
    arr, crowns = make_synthetic_chm(rows=40, cols=40, cell=1.0)
    arr[arr == -9999.0] = 0.2
    xs, ys, zs = [], [], []
    for r in range(40):
        for c in range(40):
            if r == 20 and c == 20:
                continue  # 1-cell hole for fill comparison
            xs.append(ORIGIN_X + c + 0.5)
            ys.append(ORIGIN_Y - r - 0.5)
            zs.append(float(arr[r, c]))
    las_dir = laz_work / "input"
    las_dir.mkdir(exist_ok=True)
    las_file = las_dir / "synth.laz"
    write_las(las_file, np.array(xs), np.array(ys), np.array(zs))

    laz_out = laz_work / "laz_out"
    res = run_tool([
        str(lazuli_exe),
        "--nodefault",
        "--las", str(las_dir),
        "--dem-algo", "none",
        "--output", str(laz_out),
        "--out-crs", UTM,
        "--csm-cellsize", "1",
        "--smooth", "3",
        "--footprint", "0.4",
        "--canopy", "2",
        "--do-watershed",
        "--do-mcgaughey",
        "--thread", "2",
    ], "lazuli_parity")
    if res.returncode != 0:
        check(False, "Lazuli release parity run exited 0")
        return

    csm_files = list((laz_out / "CanopySurfaceModel").glob("*.tif"))
    check(len(csm_files) >= 1, f"Lazuli wrote CSM raster ({len(csm_files)} file(s))")
    if not csm_files:
        return
    laz_csm_path = csm_files[0]
    laz_csm, laz_nd, laz_tf, _ = read_raster(laz_csm_path)
    laz_bounds = rasterio.transform.array_bounds(laz_csm.shape[0], laz_csm.shape[1], laz_tf)

    # Compare FUSION2 canopymodel on the exact same LAS & extent
    f2_csm_path = laz_work / "f2_csm.tif"
    run_tool([
        str(exe_dir / "canopymodel.exe"), str(las_file), f"/output:{f2_csm_path}",
        "/cellsize:1", "/smooth:3", "/fill:5", "/fill-neighbors:6", "/footprint:0.4",
        f"/extent:{laz_bounds[0]},{laz_bounds[1]},{laz_bounds[2]},{laz_bounds[3]}",
    ], "f2_csm_parity")
    f2_csm, f2_nd, _, _ = read_raster(f2_csm_path)
    if laz_csm.shape == f2_csm.shape:
        both = (laz_csm != laz_nd) & (f2_csm != f2_nd)
        one_sided = int(((laz_csm != laz_nd) ^ (f2_csm != f2_nd)).sum())
        max_diff = float(np.max(np.abs(laz_csm[both] - f2_csm[both]))) if both.any() else 0.0
        check(max_diff < 0.01 and one_sided == 0,
              f"canopymodel CSM matches Lazuli within 0.01 m (max diff {max_diff:.6f} m, one-sided nodata={one_sided}, cells={int(both.sum())})")
    else:
        print(f"  info  CSM shapes differ (Lazuli {laz_csm.shape} vs FUSION2 {f2_csm.shape}); comparing TAO on Lazuli's exact CSM")

    # Compare HighPoints, Watershed, and McGaughey on Lazuli's EXACT CSM raster
    f2_tops = laz_work / "f2_tops.csv"
    f2_ws_ras = laz_work / "f2_ws.tif"
    f2_ws_csv = laz_work / "f2_ws.csv"
    f2_mcg_gpkg = laz_work / "f2_mcg.gpkg"
    f2_mcg_csv = laz_work / "f2_mcg.csv"
    run_tool([str(exe_dir / "canopymaxima.exe"), str(laz_csm_path), f"/output:{f2_tops}", "/method:highpoints", "/minht:2"], "f2_tops_parity")
    run_tool([str(exe_dir / "treeseg.exe"), str(laz_csm_path), "/method:watershed", "/id-method:highpoints", "/minht:2", f"/output-raster:{f2_ws_ras}", f"/output-table:{f2_ws_csv}"], "f2_ws_parity")
    run_tool([str(exe_dir / "treeseg.exe"), str(laz_csm_path), "/method:mcgaughey", "/id-method:highpoints", "/minht:2", f"/output-polygons:{f2_mcg_gpkg}", f"/output-table:{f2_mcg_csv}"], "f2_mcg_parity")

    laz_ws_files = list((laz_out / "TreeApproximateObjects" / "Watershed" / "SegmentRasters").glob("*.tif"))
    laz_ws_files = [p for p in laz_ws_files if p.suffix.lower() == ".tif"]
    f2_top_rows = list(csv.DictReader(f2_tops.open()))
    f2_ws_rows = list(csv.DictReader(f2_ws_csv.open()))
    f2_mcg_rows = list(csv.DictReader(f2_mcg_csv.open()))
    print(f"  info  FUSION2 tops={len(f2_top_rows)}, watershed={len(f2_ws_rows)}, mcgaughey={len(f2_mcg_rows)}")
    if laz_ws_files:
        laz_ws, laz_ws_nd, _, _ = read_raster(laz_ws_files[0])
        f2_ws, f2_ws_nd, _, _ = read_raster(f2_ws_ras)
        laz_ids = np.unique(laz_ws[laz_ws != laz_ws_nd])
        f2_ids = np.unique(f2_ws[f2_ws != f2_ws_nd])
        check(len(laz_ids) == len(f2_ids), f"Watershed crown count matches Lazuli ({len(f2_ids)} vs {len(laz_ids)})")
        laz_assigned = int((laz_ws != laz_ws_nd).sum())
        f2_assigned = int((f2_ws != f2_ws_nd).sum())
        print(f"  info  Watershed assigned pixels: FUSION2 {f2_assigned} vs Lazuli {laz_assigned}")
    laz_mcg_files = list((laz_out / "TreeApproximateObjects" / "McGaughey" / "SegmentPolygons").glob("*.shp"))
    if laz_mcg_files:
        print(f"  info  Lazuli McGaughey shapefile present: {laz_mcg_files[0].name}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("exe_dir", type=Path)
    parser.add_argument("work_dir", type=Path)
    parser.add_argument("--lazuli", type=Path, default=None)
    args = parser.parse_args()

    args.work_dir.mkdir(parents=True, exist_ok=True)
    test_canopymodel(args.exe_dir, args.work_dir)
    test_canopymaxima(args.exe_dir, args.work_dir)
    test_treeseg(args.exe_dir, args.work_dir)
    if args.lazuli is not None:
        compare_with_lazuli(args.exe_dir, args.work_dir, args.lazuli)

    if failures:
        print(f"FAILED: {failures} check(s)")
        sys.exit(1)
    print("ALL CHECKS PASSED")


if __name__ == "__main__":
    main()
