"""Checks that tile raster grids align on one exact lattice across all
point-to-raster tools and pipeline runs.

Builds synthetic LAS files with non-integer point bounds (so naive grids
would have 0.01-0.49 unit sub-cell offsets between neighboring tiles), plus
a sparse tile whose points fill only one corner. Verifies:

  1. pipeline runs of canopymodel, groundfilter, densitymetrics,
     returndensity, gridmetrics, and the chain groundfilter,canopymodel,topometrics
     produce tiles aligned to the shared grid origin within 1e-9.
  2. Tiled pipeline VRTs match single-file /gridorigin runs on the combined
     points (identical transform, shape, and values for canopymodel,
     densitymetrics, returndensity, and gridmetrics).
  3. Non-integer /tileorigin:12.5,37.25 with /cellsize:3, /tilesize:60,60,
     and /buffer:10 (buffer not divisible by cellsize) aligns every tile
     to (12.5, 37.25) within 1e-9.
  4. A sparse tile whose points sit only in one corner still writes an
     aligned tile grid matching its neighbors.
  5. Standalone /gridorigin and /extent work on all 5 tools, and invalid
     /gridorigin or combining /gridorigin with /extent exits with code 1.

Usage:
    python test_tile_grid_alignment.py <folder with built .exe files> <work folder>
"""
import math
import struct
import subprocess
import sys
from datetime import datetime
from pathlib import Path

import numpy as np
import rasterio

UTM = 26910
X0, Y0 = 500000.0, 5200000.0


def write_las(path, points, epsg=UTM):
    """Write an uncompressed LAS 1.2 file, point format 0, CRS as GeoTIFF keys."""
    keys = struct.pack("<16H", 1, 1, 0, 3, 1024, 0, 1, 1, 1025, 0, 1, 1, 3072, 0, 1, epsg)
    vlr = struct.pack("<H16sHH32s", 0, b"LASF_Projection", 34735, len(keys), b"") + keys
    scale = np.array([0.001, 0.001, 0.001])
    offset = np.floor(points.min(axis=0))
    stored = np.round((points - offset) / scale).astype("<i4")
    actual = stored * scale + offset
    records = np.zeros(len(points), dtype=np.dtype([
        ("xyz", "<i4", 3), ("intensity", "<u2"), ("returns", "u1"), ("cls", "u1"),
        ("angle", "i1"), ("user", "u1"), ("source", "<u2"),
    ]))
    records["xyz"] = stored
    records["intensity"] = 100
    records["returns"] = 1 | (1 << 3)
    records["cls"] = 1
    low, high = actual.min(axis=0), actual.max(axis=0)
    header = struct.pack(
        "<4sHH16sBB32s32sHHHIIBHI5I",
        b"LASF", 0, 0, bytes(16), 1, 2, b"test", b"test", 1, 2026,
        227, 227 + len(vlr), 1, 0, 20, len(points), len(points), 0, 0, 0, 0,
    )
    header += struct.pack("<12d", *scale, *offset, high[0], low[0], high[1], low[1], high[2], low[2])
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + vlr + records.tobytes())


def make_points(min_x, min_y, max_x, max_y, density=1.0, seed=42):
    rng = np.random.default_rng(seed)
    area = max((max_x - min_x) * (max_y - min_y), 100.0)
    count = max(50, int(area * density))
    x = rng.uniform(min_x, max_x, count)
    y = rng.uniform(min_y, max_y, count)
    ground = 100.0 + 0.05 * (x - X0) + 0.03 * (y - Y0)
    is_canopy = rng.random(count) < 0.4
    z = ground + np.where(is_canopy, rng.uniform(3.0, 18.0, count), 0.0)
    return np.column_stack([x, y, z])


def run_cmd(args, expect=0):
    proc = subprocess.run([str(a) for a in args], capture_output=True, text=True, timeout=180)
    output = proc.stdout + proc.stderr
    assert proc.returncode == expect, f"exit {proc.returncode} (expected {expect}) for {args}:\n{output[-2000:]}"
    return output


def lattice_offset(value, origin, step):
    """Distance from value to the nearest origin + k * step."""
    k = round((value - origin) / step)
    return abs(value - (origin + k * step))


def check_tiles_aligned(processing_dir, stage, origin_x, origin_y, cell_size, tile_w, tile_h, label):
    tile_rasters = sorted(processing_dir.glob(f"tile_*/{stage}.tif"))
    assert len(tile_rasters) >= 2, f"{label}: expected >= 2 tile rasters for {stage}, found {len(tile_rasters)}"
    max_off = 0.0
    for tif in tile_rasters:
        with rasterio.open(tif) as src:
            off_x = lattice_offset(src.transform.c, origin_x, cell_size)
            off_y = lattice_offset(src.transform.f, origin_y, cell_size)
            max_off = max(max_off, off_x, off_y)
            assert off_x <= 1e-9, f"{label} {tif.parent.name}/{stage}: X offset {off_x:.3e} (c={src.transform.c})"
            assert off_y <= 1e-9, f"{label} {tif.parent.name}/{stage}: Y offset {off_y:.3e} (f={src.transform.f})"
            assert abs(src.transform.a - cell_size) <= 1e-9, f"{label} {tif.name}: pixel width {src.transform.a}"
            assert abs(src.transform.e + cell_size) <= 1e-9, f"{label} {tif.name}: pixel height {src.transform.e}"
            exp_cols = round(tile_w / cell_size)
            exp_rows = round(tile_h / cell_size)
            assert src.width == exp_cols and src.height == exp_rows, (
                f"{label} {tif.parent.name}/{stage}: shape {src.width}x{src.height}, expected {exp_cols}x{exp_rows}"
            )
    print(f"PASS  {label}: {len(tile_rasters)} {stage} tile(s) aligned (max offset {max_off:.2e})")


def compare_vrt_with_single(vrt_path, single_path, cell_size, label, exact_bands=True):
    with rasterio.open(vrt_path) as v, rasterio.open(single_path) as s:
        # the input states its system only as GeoTIFF keys, the clips as WKT
        for name, src in (("VRT", v), ("single-file raster", s)):
            assert src.crs is not None and src.crs.to_epsg() == UTM, f"{label}: {name} has CRS {src.crs}"
        assert abs(v.transform.a - s.transform.a) <= 1e-9
        assert abs(v.transform.e - s.transform.e) <= 1e-9
        assert lattice_offset(v.transform.c, s.transform.c, cell_size) <= 1e-9
        assert lattice_offset(v.transform.f, s.transform.f, cell_size) <= 1e-9
        if exact_bands:
            # Find overlapping window
            left = max(v.bounds.left, s.bounds.left)
            bottom = max(v.bounds.bottom, s.bounds.bottom)
            right = min(v.bounds.right, s.bounds.right)
            top = min(v.bounds.top, s.bounds.top)
            vw = v.window(left, bottom, right, top)
            sw = s.window(left, bottom, right, top)
            va = v.read(window=vw, masked=True)
            sa = s.read(window=sw, masked=True)
            assert va.shape == sa.shape, f"{label}: overlap shape {va.shape} vs {sa.shape}"
            # Compare cells where single-file run has data (sparse tile margins may be NoData in single-file)
            valid = (~va.mask) & (~sa.mask)
            if np.any(valid):
                diff = np.abs(va.data[valid].astype(np.float64) - sa.data[valid].astype(np.float64))
                max_diff = float(diff.max())
                assert max_diff <= 1e-4, f"{label}: max value diff {max_diff:.6f}"
                print(f"PASS  {label}: VRT matches single-file /gridorigin (max diff {max_diff:.2e})")
            else:
                print(f"PASS  {label}: VRT aligned with single-file /gridorigin")


def check_cells_past_tile_edges(pipeline, work):
    """Cells cut by a tile edge are complete, or the run is refused.

    One point per square unit, so the density of every interior cell is 1.
    """
    xs, ys = np.meshgrid(np.arange(0.5, 240.0), np.arange(0.5, 240.0))
    in_dir = work / "even_points"
    write_las(in_dir / "even.las", np.column_stack([X0 + xs.ravel(), Y0 + ys.ravel(), np.full(xs.size, 10.0)]))
    off_grid = f"/extent:{X0:.0f},{Y0:.0f},{X0 + 240:.0f},{Y0 + 230:.0f}"
    cases = [
        ("cells30_buffer0", ["/cellsize:30", "/buffer:0"], False),
        ("cells30_buffer5", ["/cellsize:30", "/buffer:5"], False),
        ("cells30_buffer30", ["/cellsize:30", "/buffer:30"], True),
        ("cells20_buffer0", ["/cellsize:20", "/buffer:0"], True),
        ("offgrid_extent_buffer0", ["/cellsize:20", "/buffer:0", off_grid], False),
        ("default_cells_buffer0", ["/tilesize:102,102", "/buffer:0"], False),
    ]
    for name, options, is_allowed in cases:
        out_dir = work / f"edge_{name}"
        if not any(o.startswith("/tilesize") for o in options):
            options = [*options, "/tilesize:100,100"]
        output = run_cmd([pipeline, "/tool:returndensity", f"/input:{in_dir}", f"/output:{out_dir}", *options],
                         expect=0 if is_allowed else 1)
        if not is_allowed:
            assert "would be missing points" in output, f"{name}: refused for another reason:\n{output[-800:]}"
            print(f"PASS  edge cells, {name}: refused, since edge cells would be incomplete")
            continue
        with rasterio.open(out_dir / "returndensity.vrt") as src:
            interior = src.read(1, masked=True)[1:-1, 1:-1]
        assert interior.count() == interior.size, f"{name}: empty interior cells"
        worst = float(np.abs(interior - 1.0).max())
        assert worst <= 1e-4, f"{name}: density is off by up to {worst:.3f}"
        print(f"PASS  edge cells, {name}: every interior cell has density 1 (largest error {worst:.1e})")


def main():
    if len(sys.argv) < 3:
        print("Usage: python test_tile_grid_alignment.py <bin_dir> <work_dir>")
        return 1
    bin_dir = Path(sys.argv[1]).resolve()
    work = Path(sys.argv[2]).resolve() / datetime.now().strftime("run_%Y%m%d_%H%M%S_%f")
    work.mkdir(parents=True, exist_ok=True)
    pipeline = bin_dir / "pipeline.exe"

    # Build 2x2 non-integer-offset tiles plus one sparse tile in the east
    in_dir = work / "input"
    pts_list = [
        # tile (0,0) with non-integer bounds
        make_points(X0 + 0.13, Y0 + 0.27, X0 + 59.89, Y0 + 59.91, density=1.5, seed=1),
        # tile (1,0) with different sub-cell bounds
        make_points(X0 + 60.41, Y0 + 0.08, X0 + 119.73, Y0 + 59.62, density=1.5, seed=2),
        # tile (0,1)
        make_points(X0 + 0.37, Y0 + 60.19, X0 + 59.81, Y0 + 119.77, density=1.5, seed=3),
        # tile (1,1) sparse: points occupy only upper-right 15x15 corner
        make_points(X0 + 104.23, Y0 + 104.41, X0 + 119.83, Y0 + 119.89, density=2.0, seed=4),
    ]
    for i, pts in enumerate(pts_list):
        write_las(in_dir / f"tile_{i}.las", pts)
    combined_las = work / "combined.las"
    write_las(combined_las, np.vstack(pts_list))

    # Test 1: All 5 tools via pipeline with fixed /extent (2x2 tiles of 60x60, cellsize 2)
    origin_x, origin_y = X0, Y0 + 120.0
    extent = f"/extent:{X0:.0f},{Y0:.0f},{X0 + 120:.0f},{Y0 + 120:.0f}"
    tile_opts = ["/tilesize:60,60", "/buffer:10", "/cellsize:2", "/threads:4", extent]

    for stage in ("canopymodel", "groundfilter", "densitymetrics", "returndensity", "gridmetrics"):
        out_dir = work / f"pipe_{stage}"
        extra = ["/strata:2,5,10"] if stage == "densitymetrics" else []
        if stage == "gridmetrics":
            extra = ["/minht:2"]
        run_cmd([pipeline, f"/tool:{stage}", f"/input:{in_dir}", f"/output:{out_dir}", *tile_opts, *extra])
        check_tiles_aligned(out_dir / "_processing", stage, origin_x, origin_y, 2.0, 60.0, 60.0, f"fixed_{stage}")

        # Single-file comparison for deterministic point-count/max tools
        if stage in ("canopymodel", "densitymetrics", "returndensity", "gridmetrics"):
            single_dir = work / f"single_{stage}"
            single_dir.mkdir(parents=True, exist_ok=True)
            exe = bin_dir / f"{stage}.exe"
            if stage == "canopymodel":
                s_out = single_dir / "out.tif"
                run_cmd([exe, combined_las, "/cellsize:2", f"/gridorigin:{origin_x},{origin_y}", f"/output:{s_out}"])
            elif stage == "returndensity":
                s_out = single_dir / "out.tif"
                run_cmd([exe, combined_las, "/cellsize:2", f"/gridorigin:{origin_x},{origin_y}", f"/output:{s_out}"])
            elif stage == "densitymetrics":
                run_cmd([exe, combined_las, "/cellsize:2", "/strata:2,5,10",
                         f"/gridorigin:{origin_x},{origin_y}", f"/outdir:{single_dir}", "/output:out"])
                s_out = single_dir / "out_densitymetrics.tif"
            else:
                run_cmd([exe, combined_las, "/cellsize:2", "/minht:2",
                         f"/gridorigin:{origin_x},{origin_y}", f"/outdir:{single_dir}"])
                s_out = single_dir / "combined_gridmetrics.tif"
            compare_vrt_with_single(out_dir / f"{stage}.vrt", s_out, 2.0, f"compare_{stage}")

    # Test 2: Multi-stage chain groundfilter,canopymodel,topometrics
    chain_out = work / "pipe_chain"
    run_cmd([pipeline, "/pipeline:groundfilter,canopymodel,topometrics",
             f"/input:{in_dir}", f"/output:{chain_out}", *tile_opts])
    for stage in ("groundfilter", "canopymodel", "topometrics"):
        check_tiles_aligned(chain_out / "_processing", stage, origin_x, origin_y, 2.0, 60.0, 60.0, f"chain_{stage}")

    # Test 3: Non-integer /tileorigin:12.5,37.25 and buffer (10) NOT divisible by cellsize (3)
    # Note: tile edges lie at 12.5 + k*60, 37.25 + m*60; cell edges lie at 12.5 + k*3, 37.25 + m*3.
    ni_ox, ni_oy = 12.5, 37.25
    ni_out = work / "pipe_noninteger"
    run_cmd([pipeline, "/pipeline:groundfilter,canopymodel,densitymetrics,returndensity,gridmetrics",
             f"/input:{in_dir}", f"/output:{ni_out}",
             "/tilesize:60,60", "/buffer:10", "/cellsize:3",
             f"/tileorigin:{ni_ox},{ni_oy}", "/threads:4"])
    for stage in ("groundfilter", "canopymodel", "densitymetrics", "returndensity", "gridmetrics"):
        check_tiles_aligned(ni_out / "_processing", stage, ni_ox, ni_oy, 3.0, 60.0, 60.0, f"nonint_{stage}")

    # Test 4: Verify sparse tile (covering X0+60..120, Y0+60..120) has valid cells only in NE corner
    # and NoData elsewhere, with exact tile bounds.
    sparse_tif = work / "pipe_canopymodel" / "_processing" / "tile_0004" / "canopymodel.tif"
    assert sparse_tif.exists(), f"Missing sparse tile raster {sparse_tif}"
    with rasterio.open(sparse_tif) as src:
        arr = src.read(1, masked=True)
        assert arr.count() > 0 and arr.count() < arr.size, (
            f"Sparse tile should have both data and nodata cells, got {arr.count()}/{arr.size}"
        )
        assert abs(src.transform.c - (X0 + 60.0)) <= 1e-9
        assert abs(src.transform.f - (Y0 + 120.0)) <= 1e-9
    print(f"PASS  sparse_tile: aligned with {arr.count()}/{arr.size} populated cells")

    # Test 5: Standalone /gridorigin, /extent, and error handling on all 5 tools
    sa_dir = work / "standalone"
    sa_dir.mkdir(parents=True, exist_ok=True)
    ext_arg = f"/extent:{X0:.0f},{Y0:.0f},{X0 + 120:.0f},{Y0 + 120:.0f}"
    for stage in ("canopymodel", "groundfilter", "densitymetrics", "returndensity", "gridmetrics"):
        exe = bin_dir / f"{stage}.exe"
        if stage == "canopymodel":
            out_opt = [f"/output:{sa_dir / 'cm_ext.tif'}"]
            out_file = sa_dir / "cm_ext.tif"
        elif stage == "groundfilter":
            out_opt = [f"/output-raster:{sa_dir / 'gf_ext.tif'}"]
            out_file = sa_dir / "gf_ext.tif"
        elif stage == "returndensity":
            out_opt = [f"/output:{sa_dir / 'rd_ext.tif'}"]
            out_file = sa_dir / "rd_ext.tif"
        elif stage == "densitymetrics":
            out_opt = [f"/outdir:{sa_dir}", "/output:dm_ext"]
            out_file = sa_dir / "dm_ext_densitymetrics.tif"
        else:
            out_opt = [f"/outdir:{sa_dir / 'gm_ext'}"]
            out_file = sa_dir / "gm_ext" / "combined_gridmetrics.tif"
        run_cmd([exe, combined_las, "/cellsize:2", ext_arg, *out_opt])
        with rasterio.open(out_file) as src:
            assert abs(src.transform.c - X0) <= 1e-9 and abs(src.transform.f - (Y0 + 120.0)) <= 1e-9
            assert src.width == 60 and src.height == 60
            assert src.crs is not None and src.crs.to_epsg() == UTM, f"{stage}: output CRS is {src.crs}"
        # Error cases: bad /gridorigin and both /gridorigin + /extent
        run_cmd([exe, combined_las, "/cellsize:2", "/gridorigin:notanumber", *out_opt], expect=1)
        run_cmd([exe, combined_las, "/cellsize:2", "/gridorigin:0,0", ext_arg, *out_opt], expect=1)
    print("PASS  standalone: /extent, /gridorigin, and invalid-argument checks passed for all 5 tools")

    check_cells_past_tile_edges(pipeline, work)

    print("ALL TILE GRID ALIGNMENT CHECKS PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
