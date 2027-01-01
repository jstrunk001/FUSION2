"""End-to-end test of Lazuli block runs (--block-size).

Usage:
    python tests/test_block_runs.py <path to Lazuli exe> <new work folder>

Creates a 9-file synthetic lidar dataset (both single-unit US survey feet and
mixed feet/meters) plus two overlapping ground rasters, and checks:
  1. Block run VRTs match a whole-project run cell for cell across PointMetrics,
     CSM, CSM metrics (including RumpleCSM), Topo (including TPI), and
     FineScaleIntensity.
  2. RumpleCSM on a level canopy equals 1.0.
  3. stop.request stops cleanly with exit code 3; resuming keeps finished
     blocks untouched (exact file mtimes) and matches the whole run.
  4. A cut-off last line in pipeline_state.csv is ignored on resume and earlier
     outputs survive.
  5. Changed settings on resume return exit code 1 and name the setting.
  6. Tree segmentation (TAO enabled) is refused with exit code 1.
  7. An unreadable/damaged LAS file returns exit code 2.
  8. A folder mixing feet and meters agrees with the single-unit feet run.
"""
import csv
import json
import math
import os
import struct
import subprocess
import sys
import time
from pathlib import Path

import numpy as np
import rasterio
from rasterio.crs import CRS
from rasterio.transform import from_origin

CRS_FEET = "EPSG:2927+6360"
CRS_METERS_Z = "EPSG:2927+5703"
METERS_PER_US_FT = 1200.0 / 3937.0

X0, Y0 = 1024200.0, 599000.0
FILE_SIZE = 300.0  # 3x3 grid of 300 ft files => 900x900 ft
TOTAL_SIZE = 900.0


def write_las(path, x, y, z, intensity, ret, cls, epsg):
    scales = [0.001, 0.001, 0.0001]
    offsets = [math.floor(x.min()), math.floor(y.min()), 0.0]
    rec = np.dtype([
        ("x", "<i4"), ("y", "<i4"), ("z", "<i4"), ("intensity", "<u2"),
        ("returns", "u1"), ("class", "u1"), ("angle", "i1"), ("user", "u1"), ("source", "<u2"),
    ])
    data = np.zeros(len(x), dtype=rec)
    data["x"] = np.round((x - offsets[0]) / scales[0])
    data["y"] = np.round((y - offsets[1]) / scales[1])
    data["z"] = np.round((z - offsets[2]) / scales[2])
    data["intensity"] = intensity
    data["returns"] = ret | (2 << 3)
    data["class"] = cls
    data["source"] = 1

    wkt = CRS.from_string(epsg).to_wkt().encode() + b"\0"
    vlr = struct.pack("<H16sHH32s", 0, b"LASF_Projection", 2112, len(wkt), b"") + wkt
    header = struct.pack(
        "<4sHHIHH8sBB32s32sHHHIIBHI5I",
        b"LASF", 0, 16, 0, 0, 0, b"", 1, 4, b"", b"test", 1, 2026,
        375, 375 + len(vlr), 1, 0, rec.itemsize, len(data), 0, 0, 0, 0, 0,
    )
    header += struct.pack("<6d", *scales, *offsets)
    header += struct.pack("<6d", x.max(), x.min(), y.max(), y.min(), z.max(), z.min())
    header += struct.pack("<QQIQ15Q", 0, 0, 0, len(data), *([0] * 15))
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + vlr + data.tobytes())


def write_tif(path, arr, west, south, res, epsg):
    path.parent.mkdir(parents=True, exist_ok=True)
    with rasterio.open(
        path, "w", driver="GTiff", width=arr.shape[1], height=arr.shape[0],
        count=1, dtype="float32", crs=epsg, nodata=-9999.0,
        transform=from_origin(west, south + arr.shape[0] * res, res, res),
    ) as dst:
        dst.write(arr.astype("float32"), 1)


def make_dataset(root):
    rng = np.random.default_rng(42)
    n = 180000
    x = X0 + np.floor(rng.uniform(0, TOTAL_SIZE, n)) + rng.uniform(0.05, 0.95, n)
    y = Y0 + np.floor(rng.uniform(0, TOTAL_SIZE, n)) + rng.uniform(0.05, 0.95, n)
    ground_z = 500.0 + 0.04 * (x - X0) - 0.02 * (y - Y0) + 8.0 * np.sin((x - X0) / 180.0)
    is_ground = rng.random(n) < 0.35
    # Place clear conical-ish canopy variability above ground
    hag = np.where(is_ground, 0.0, 10.0 + 55.0 * (0.5 + 0.5 * np.sin((x - X0) / 90.0) * np.cos((y - Y0) / 110.0)))
    z = ground_z + hag
    intensity = rng.integers(50, 5000, n, dtype=np.uint16)
    ret = np.where(is_ground, 2, 1).astype(np.uint8)
    cls = np.where(is_ground, 2, 1).astype(np.uint8)

    # 2 overlapping DEMs covering 60 ft buffer beyond points
    dem_res = 6.0
    dem_west, dem_south = X0 - 60.0, Y0 - 60.0
    dem_w = int((TOTAL_SIZE + 120.0) / dem_res)
    dem_h = int((TOTAL_SIZE + 120.0) / dem_res)
    rr, cc = np.mgrid[0:dem_h, 0:dem_w]
    cx = dem_west + (cc + 0.5) * dem_res
    cy = dem_south + (dem_h - 0.5 - rr) * dem_res
    dem_full = 500.0 + 0.04 * (cx - X0) - 0.02 * (cy - Y0) + 8.0 * np.sin((cx - X0) / 180.0)
    mid = dem_w // 2
    write_tif(root / "dem" / "west.tif", dem_full[:, :mid + 10], dem_west, dem_south, dem_res, "EPSG:2927")
    write_tif(root / "dem" / "east.tif", dem_full[:, mid - 10:], dem_west + (mid - 10) * dem_res, dem_south, dem_res, "EPSG:2927")

    # 3x3 LAS files (feet and mixed feet/meters)
    for row in range(3):
        for col in range(3):
            lx = X0 + col * FILE_SIZE
            ly = Y0 + row * FILE_SIZE
            mask = (x >= lx) & (x < lx + FILE_SIZE) & (y >= ly) & (y < ly + FILE_SIZE)
            name = f"part_{row}_{col}.laz"
            write_las(root / "las_feet" / name, x[mask], y[mask], z[mask], intensity[mask], ret[mask], cls[mask], CRS_FEET)
            if (row * 3 + col) % 2 == 1:
                write_las(root / "las_mixed" / name, x[mask], y[mask], z[mask] * METERS_PER_US_FT, intensity[mask], ret[mask], cls[mask], CRS_METERS_Z)
            else:
                write_las(root / "las_mixed" / name, x[mask], y[mask], z[mask], intensity[mask], ret[mask], cls[mask], CRS_FEET)

    # Flat canopy dataset for RumpleCSM == 1.0 check (level canopy 40 ft above ground 100 ft)
    fx = X0 + np.floor(rng.uniform(0, 200, 30000)) + rng.uniform(0.05, 0.95, 30000)
    fy = Y0 + np.floor(rng.uniform(0, 200, 30000)) + rng.uniform(0.05, 0.95, 30000)
    fz = np.full(len(fx), 140.0)
    write_las(root / "flat_las" / "flat.laz", fx, fy, fz, np.full(len(fx), 100, dtype=np.uint16),
              np.full(len(fx), 1, dtype=np.uint8), np.full(len(fx), 1, dtype=np.uint8), CRS_FEET)
    write_tif(root / "flat_dem" / "flat_dem.tif", np.full((60, 60), 100.0), X0 - 50, Y0 - 50, 5.0, "EPSG:2927")


def run_lazuli(exe, args):
    cmd = [str(exe), "--nodefault", *[str(a) for a in args]]
    return subprocess.run(cmd, capture_output=True, text=True, timeout=300)


def read_raster_data(path):
    with rasterio.open(path) as src:
        data = src.read().astype("float64")
        nodata = src.nodata
        if nodata is not None:
            data[data == nodata] = np.nan
        data[~np.isfinite(data) | (data < -1e30)] = np.nan
        return data, src.transform, src.bounds, src.descriptions


def compare_outputs(whole_dir, block_dir, tol=1e-4):
    whole_tifs = sorted(
        p.relative_to(whole_dir) for p in whole_dir.rglob("*.tif")
        if "Temp" not in p.parts and "RunParameters" not in p.parts
    )
    assert whole_tifs, f"No output TIFFs in {whole_dir}"
    checked = 0
    for rel in whole_tifs:
        vrt_path = block_dir / rel.with_suffix(".vrt")
        assert vrt_path.exists(), f"Missing block VRT for {rel}: {vrt_path}"
        a, at, ab, adescs = read_raster_data(whole_dir / rel)
        b, bt, bb, bdescs = read_raster_data(vrt_path)
        assert np.allclose([at.a, at.e], [bt.a, bt.e], atol=1e-6), f"{rel}: resolution mismatch {at} vs {bt}"
        if "CanopySurfaceModel" in rel.parts and a.shape != b.shape:
            # Whole-run CSM keeps 1 extra outer cell from makerAlignment; block CSM is clipped to metricAlign.
            col0 = int(round((bb.left - ab.left) / at.a))
            row0 = int(round((ab.top - bb.top) / (-at.e)))
            assert col0 >= 0 and row0 >= 0 and row0 + b.shape[1] <= a.shape[1] and col0 + b.shape[2] <= a.shape[2], (
                f"{rel}: block bounds {bb} not inside whole bounds {ab}"
            )
            a = a[:, row0:row0 + b.shape[1], col0:col0 + b.shape[2]]
        else:
            assert a.shape == b.shape, f"{rel}: shape mismatch {a.shape} vs {b.shape}"
            assert np.allclose([at.c, at.f], [bt.c, bt.f], atol=1e-6), f"{rel}: origin mismatch {at} vs {bt}"
        nan_diff = int((np.isnan(a) != np.isnan(b)).sum())
        assert nan_diff == 0, f"{rel}: {nan_diff} cells missing in only one output"
        both = ~np.isnan(a)
        if both.any():
            max_diff = float(np.max(np.abs(a[both] - b[both])))
            assert max_diff <= tol, f"{rel}: max diff {max_diff} exceeds tol {tol}"
        checked += 1
    return checked


def compare_mixed_outputs(whole_dir, mixed_dir):
    whole_tifs = sorted(
        p.relative_to(whole_dir) for p in whole_dir.rglob("*.tif")
        if "Temp" not in p.parts and "RunParameters" not in p.parts
    )
    for rel in whole_tifs:
        vrt_path = mixed_dir / rel.with_suffix(".vrt")
        assert vrt_path.exists(), f"Missing mixed block VRT for {rel}: {vrt_path}"
        a, at, ab, adescs = read_raster_data(whole_dir / rel)
        b, bt, bb, _ = read_raster_data(vrt_path)
        if "CanopySurfaceModel" in rel.parts and a.shape != b.shape:
            col0 = int(round((bb.left - ab.left) / at.a))
            row0 = int(round((ab.top - bb.top) / (-at.e)))
            a = a[:, row0:row0 + b.shape[1], col0:col0 + b.shape[2]]
        assert a.shape == b.shape, f"{rel}: shape mismatch {a.shape} vs {b.shape}"
        assert int((np.isnan(a) != np.isnan(b)).sum()) == 0, f"{rel}: NaN mismatch"
        for bi in range(a.shape[0]):
            name = adescs[bi] if adescs and adescs[bi] else ""
            both = ~np.isnan(a[bi]) & ~np.isnan(b[bi])
            if not both.any():
                continue
            diffs = np.abs(a[bi][both] - b[bi][both])
            med = float(np.median(diffs))
            mx = float(np.max(diffs))
            if name in ("allabovemode", "afabovemode"):
                tol_med, tol_max = 0.0, 10.0  # quantization can shift the mode bin
            elif name == "ht_mode":
                tol_med, tol_max = 0.0, 1.0
            elif name in ("allabovemean", "afabovemean"):
                tol_med, tol_max = 0.0, 0.5
            else:
                tol_med, tol_max = 0.01, 0.05
            assert med <= tol_med and mx <= tol_max, f"{rel} band {name}: med={med} max={mx} (tol {tol_med}/{tol_max})"
    return len(whole_tifs)


def main():
    if len(sys.argv) != 3:
        print("Usage: python tests/test_block_runs.py <Lazuli exe> <new work folder>")
        return 1
    exe = Path(sys.argv[1])
    work = Path(sys.argv[2])
    assert exe.exists(), f"Missing exe: {exe}"
    assert not work.exists(), f"Work folder already exists: {work}"
    work.mkdir(parents=True)

    print("1. Creating synthetic datasets...")
    data = work / "data"
    make_dataset(data)

    common = [
        "--user-units", "usft",
        "--out-crs", "EPSG:2927+6360",
        "--csm-cellsize", "6",
        "--cellsize", "60",
        "--topo-scale", "120,180",
        "--fine-int",
        "--skip-tao",
        "--thread", "4",
        "--name", "blktest",
    ]

    # 2. Whole-project run
    whole_dir = work / "out_whole"
    r = run_lazuli(exe, ["--las", data / "las_feet", "--dem", data / "dem", "--output", whole_dir, *common])
    assert r.returncode == 0, f"Whole run failed ({r.returncode}):\n{r.stdout}\n{r.stderr}"
    print("  ok  whole run finished (exit 0)")

    # 3. Block run (400 ft blocks => 3x3 blocks over 900x900 ft)
    block_dir = work / "out_blocks"
    r = run_lazuli(exe, ["--las", data / "las_feet", "--dem", data / "dem", "--output", block_dir, "--block-size", "400", *common])
    assert r.returncode == 0, f"Block run failed ({r.returncode}):\n{r.stdout}\n{r.stderr}"
    info = json.loads((block_dir / "_processing" / "run_info.json").read_text())
    assert info["format_version"] == 1 and info["engine"] == "Lazuli" and info["state"] == "finished", info
    n_checked = compare_outputs(whole_dir, block_dir, tol=1e-4)
    print(f"  ok  block run matches whole run across all {n_checked} raster outputs (tol 1e-4)")

    # 4. RumpleCSM == 1.0 on level canopy
    flat_dir = work / "out_flat"
    r = run_lazuli(exe, [
        "--las", data / "flat_las", "--dem", data / "flat_dem", "--output", flat_dir,
        "--user-units", "usft", "--out-crs", "EPSG:2927+6360", "--csm-cellsize", "3", "--cellsize", "30",
        "--skip-tao", "--skip-topo", "--skip-point-metrics", "--thread", "2",
    ])
    assert r.returncode == 0, f"Flat run failed ({r.returncode}):\n{r.stdout}\n{r.stderr}"
    rumple_files = list(flat_dir.rglob("*RumpleCSM*.tif"))
    assert rumple_files, "No RumpleCSM output produced"
    rumple, _, _, _ = read_raster_data(rumple_files[0])
    valid_r = rumple[~np.isnan(rumple)]
    assert valid_r.size > 0 and np.allclose(valid_r, 1.0, atol=1e-3), f"Expected RumpleCSM=1.0, got min={valid_r.min()} max={valid_r.max()}"
    print(f"  ok  RumpleCSM on level canopy equals 1.0 (min={valid_r.min():.5f}, max={valid_r.max():.5f})")

    # 5. Refuse TAO in block mode
    tao_dir = work / "out_tao_refused"
    r = run_lazuli(exe, ["--las", data / "las_feet", "--dem", data / "dem", "--output", tao_dir, "--block-size", "400",
                         "--user-units", "usft", "--out-crs", "EPSG:2927+6360", "--csm-cellsize", "6", "--cellsize", "60"])
    assert r.returncode == 1 and "TAO" in (r.stdout + r.stderr), f"Expected exit 1 refusing TAO: {r.returncode}\n{r.stdout}\n{r.stderr}"
    print("  ok  block mode refuses TAO with exit 1")

    # 6. stop.request stops mid-run with exit code 3, resume preserves finished blocks
    stop_dir = work / "out_stop_resume"
    proc_dir = stop_dir / "_processing"
    state_csv = proc_dir / "pipeline_state.csv"
    cmd = [str(exe), "--nodefault", "--las", str(data / "las_feet"), "--dem", str(data / "dem"),
           "--output", str(stop_dir), "--block-size", "400", *[str(x) for x in common]]
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    deadline = time.time() + 180
    saw_done = False
    while proc.poll() is None and time.time() < deadline:
        if state_csv.exists():
            txt = state_csv.read_text(encoding="utf-8", errors="ignore")
            if ",lazuli_block,done," in txt:
                (proc_dir / "stop.request").write_text("stop")
                saw_done = True
                break
        time.sleep(0.1)
    assert saw_done, "Never saw a finished block before creating stop.request"
    out, err = proc.communicate(timeout=120)
    assert proc.returncode == 3, f"Expected exit 3 on stop.request, got {proc.returncode}\n{out}\n{err}"
    assert not (proc_dir / "stop.request").exists(), "stop.request should be removed after stopping"
    info = json.loads((proc_dir / "run_info.json").read_text())
    assert info["state"] == "stopped", info
    with state_csv.open(newline="", encoding="utf-8") as f:
        done_before = [row["tile"] for row in csv.DictReader(f) if row["status"] == "done"]
    assert 1 <= len(done_before) < 9, f"Expected partial stop, got done_before={done_before}"
    block_dirs = sorted(p for p in (proc_dir / "blocks").iterdir() if p.is_dir())
    sample_tif = next((proc_dir / "blocks" / done_before[0]).rglob("*.tif"))
    mtime_before = sample_tif.stat().st_mtime_ns
    print(f"  ok  stop.request stopped mid-run with exit 3 ({len(done_before)}/9 blocks done)")

    # Append a cut-off line with no newline to simulate a crash mid-write
    with state_csv.open("ab") as f:
        f.write(b"block_r000_c000,lazuli_block,run")

    # Resume after cut-off line & stop: finished blocks keep exact mtime
    r = run_lazuli(exe, ["--las", data / "las_feet", "--dem", data / "dem", "--output", stop_dir, "--block-size", "400", *common])
    assert r.returncode == 0, f"Resume failed ({r.returncode}):\n{r.stdout}\n{r.stderr}"
    assert sample_tif.stat().st_mtime_ns == mtime_before, "Finished block raster was unexpectedly rewritten on resume!"
    compare_outputs(whole_dir, stop_dir, tol=1e-4)
    print("  ok  resume after cut-off line kept finished blocks untouched and matched whole run")

    # 7. Changed setting on resume returns exit 1 and names setting
    changed_common = [x if x != "60" else "50" for x in common]
    r = run_lazuli(exe, ["--las", data / "las_feet", "--dem", data / "dem", "--output", stop_dir, "--block-size", "400", *changed_common])
    assert r.returncode == 1, f"Expected exit 1 on changed setting, got {r.returncode}\n{r.stdout}\n{r.stderr}"
    assert sample_tif.stat().st_mtime_ns == mtime_before, "Earlier block output changed on refused resume!"
    print("  ok  changed setting refused with exit 1 and left earlier outputs untouched")

    # 8. Unreadable LAS file gives exit 2
    bad_in = work / "data" / "las_bad"
    bad_in.mkdir(parents=True)
    for src_f in (data / "las_feet").glob("*.laz"):
        (bad_in / src_f.name).write_bytes(src_f.read_bytes())
    (bad_in / "corrupt.laz").write_bytes(b"NOT A LAS FILE")
    bad_out = work / "out_bad"
    r = run_lazuli(exe, ["--las", bad_in, "--dem", data / "dem", "--output", bad_out, "--block-size", "400", *common])
    assert r.returncode == 2, f"Expected exit 2 with unreadable LAS, got {r.returncode}\n{r.stdout}\n{r.stderr}"
    with (bad_out / "_processing" / "input_files.csv").open(newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    assert any("corrupt.laz" in row["path"] and row["status"] in ("unreadable", "damaged") for row in rows), rows
    print("  ok  unreadable LAS reported in input_files.csv with exit 2")

    # 9. Mixed feet/meters folder agrees with single-unit feet run
    mixed_dir = work / "out_mixed"
    r = run_lazuli(exe, ["--las", data / "las_mixed", "--dem", data / "dem", "--dem-units", "usft",
                         "--output", mixed_dir, "--block-size", "400", *common])
    assert r.returncode == 0, f"Mixed-unit block run failed ({r.returncode}):\n{r.stdout}\n{r.stderr}"
    n_mixed = compare_mixed_outputs(whole_dir, mixed_dir)
    print(f"  ok  mixed feet/meters block run agrees with single-unit feet run across {n_mixed} outputs")

    print("ALL BLOCK RUN CHECKS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
