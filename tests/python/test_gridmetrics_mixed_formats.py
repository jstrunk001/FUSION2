"""End-to-end test for gridmetrics on a mixed point-format folder.

Usage: python test_gridmetrics_mixed_formats.py <folder with gridmetrics.exe> <new work folder>

Creates a format-1 file (no RGB/NIR) that sorts first and a format-8 file
(with RGB and NIR) that sorts second, placing points in both separate cells
and one shared cell. Confirms that:
1. RGB and NIR columns/bands are emitted even though the first file is format 1.
2. Points from the format-1 file do not inject fake zeros into RGB/NIR stats.
3. A cell containing only format-1 points reports NA/noheight for RGB/NIR.
4. Both single-file multi-input mode and batch mode produce identical spectral stats.
"""
import csv
import math
import struct
import subprocess
import sys
from pathlib import Path

import numpy
from rasterio.crs import CRS

UTM = "EPSG:26910"
WEST, SOUTH = 500000.0, 5200000.0

failures = 0


def check(condition, text):
    global failures
    if not condition:
        failures += 1
    print(("  ok    " if condition else "  FAIL  ") + text)


def write_las(path, points, point_format):
    """Writes a LAS 1.4 file with format 1 (no RGB/NIR) or format 8 (RGB+NIR)."""
    scales = [0.001, 0.001, 0.001]
    offsets = [math.floor(points[name].min()) for name in "xyz"]
    n = len(points["x"])

    if point_format == 1:
        dtype = [
            ("x", "<i4"), ("y", "<i4"), ("z", "<i4"),
            ("intensity", "<u2"), ("returns", "u1"), ("class", "u1"),
            ("angle", "i1"), ("user", "u1"), ("source", "<u2"),
            ("time", "<f8"),
        ]
        data = numpy.zeros(n, dtype=dtype)
        for name, off, sc in zip("xyz", offsets, scales):
            data[name] = numpy.round((points[name] - off) / sc)
        data["intensity"] = points["intensity"]
        data["returns"] = 1 | (1 << 3)
        data["class"] = 1
        data["source"] = 1
        data["time"] = points["time"]
        rec_len = data.itemsize
    elif point_format == 8:
        dtype = [
            ("x", "<i4"), ("y", "<i4"), ("z", "<i4"),
            ("intensity", "<u2"), ("ret1", "u1"), ("ret2", "u1"),
            ("class", "u1"), ("user", "u1"), ("angle", "<i2"),
            ("source", "<u2"), ("time", "<f8"),
            ("red", "<u2"), ("green", "<u2"), ("blue", "<u2"), ("nir", "<u2"),
        ]
        data = numpy.zeros(n, dtype=dtype)
        for name, off, sc in zip("xyz", offsets, scales):
            data[name] = numpy.round((points[name] - off) / sc)
        data["intensity"] = points["intensity"]
        data["ret1"] = 1 | (1 << 4)
        data["class"] = 1
        data["source"] = 2
        data["time"] = points["time"]
        data["red"] = points["red"]
        data["green"] = points["green"]
        data["blue"] = points["blue"]
        data["nir"] = points["nir"]
        rec_len = data.itemsize
    else:
        raise ValueError(f"Unsupported format {point_format}")

    wkt = CRS.from_string(UTM).to_wkt().encode() + b"\0"
    vlr = struct.pack("<H16sHH32s", 0, b"LASF_Projection", 2112, len(wkt), b"") + wkt
    header = struct.pack(
        "<4sHHIHH8sBB32s32sHHHIIBHI5I",
        b"LASF", 0, 16, 0, 0, 0, b"", 1, 4, b"", b"test", 1, 2026,
        375, 375 + len(vlr), 1, point_format, rec_len, n, *([0] * 5),
    )
    header += struct.pack("<6d", *scales, *offsets)
    for name in "xyz":
        header += struct.pack("<2d", float(points[name].max()), float(points[name].min()))
    header += struct.pack("<QQIQ15Q", 0, 0, 0, n, *([0] * 15))
    assert len(header) == 375
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + vlr + data.tobytes())


def read_table_by_cell(path):
    rows = {}
    with open(path, newline="") as f:
        for row in csv.DictReader(f):
            col = round((float(row["X"]) - WEST - 5.0) / 10.0)
            row_idx = round((float(row["Y"]) - SOUTH - 5.0) / 10.0)
            rows[(col, row_idx)] = row
    return rows


def main():
    programs, work = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    gm = programs / "gridmetrics.exe"
    mixed = work / "mixed"
    mixed.mkdir(parents=True, exist_ok=False)

    # Cell (0, 0): format-1 only (x in [WEST+1, WEST+9], y in [SOUTH+1, SOUTH+9])
    # Cell (1, 0): BOTH format-1 and format-8 (x in [WEST+11, WEST+19], y in [SOUTH+1, SOUTH+9])
    # Cell (2, 0): format-8 only (x in [WEST+21, WEST+29], y in [SOUTH+1, SOUTH+9])
    f1_pts = {
        "x": numpy.array([WEST + 5.0, WEST + 5.0, WEST + 15.0, WEST + 15.0]),
        "y": numpy.array([SOUTH + 5.0, SOUTH + 5.0, SOUTH + 5.0, SOUTH + 5.0]),
        "z": numpy.array([10.0, 12.0, 14.0, 16.0]),
        "intensity": numpy.array([100, 100, 100, 100]),
        "time": numpy.array([1.0, 2.0, 3.0, 4.0]),
    }
    f8_pts = {
        "x": numpy.array([WEST + 15.0, WEST + 15.0, WEST + 25.0, WEST + 25.0]),
        "y": numpy.array([SOUTH + 5.0, SOUTH + 5.0, SOUTH + 5.0, SOUTH + 5.0]),
        "z": numpy.array([20.0, 22.0, 24.0, 26.0]),
        "intensity": numpy.array([200, 200, 200, 200]),
        "time": numpy.array([5.0, 6.0, 7.0, 8.0]),
        "red": numpy.array([1000, 1200, 2000, 2200]),
        "green": numpy.array([3000, 3200, 4000, 4200]),
        "blue": numpy.array([5000, 5200, 6000, 6200]),
        "nir": numpy.array([7000, 7200, 8000, 8200]),
    }
    # Name format-1 file so it sorts strictly BEFORE format-8 file.
    a_las = mixed / "a_fmt1.las"
    b_las = mixed / "b_fmt8.las"
    write_las(a_las, f1_pts, 1)
    write_las(b_las, f8_pts, 8)

    for mode, extra_args in (
        ("single", [str(a_las), str(b_las), "/gridorigin:0,0", "/outdir:" + str(work / "single"),
                    "/output-table:" + str(work / "single.csv")]),
        ("batch_filepar", [str(mixed), "/batch", "/tilesize:20,20", "/buffer:5",
                           "/outdir:" + str(work / "batch_fp"),
                           "/output-table:" + str(work / "batch_fp.csv")]),
        ("batch_tiled", [str(mixed), "/batch", "/tilesize:20,20", "/buffer:5", "/maxmem:0.0000001",
                         "/outdir:" + str(work / "batch_tiled"),
                         "/output-table:" + str(work / "batch_tiled.csv")]),
    ):
        cmd = [str(gm), "/cellsize:10", "/minht:2", "/rgb:all", "/noheight:-999", *extra_args]
        res = subprocess.run(cmd, capture_output=True, text=True, timeout=60, cwd=work)
        check(res.returncode == 0, f"{mode}: exit code {res.returncode}\n{res.stdout}{res.stderr}")
        if res.returncode != 0:
            continue
        csv_path = work / (f"{mode}.csv" if mode == "single" else f"{mode}.csv")
        if mode == "batch_filepar":
            csv_path = work / "batch_fp.csv"
        rows = read_table_by_cell(csv_path)
        check(len(rows) == 3, f"{mode}: got {len(rows)} cells (expected 3)")
        sample = next(iter(rows.values()))
        for col in ("red_mean", "green_mean", "blue_mean", "nir_mean"):
            check(col in sample, f"{mode}: column {col} present")

        # Format-1-only cell: no fake zeros; must be /noheight (-999)
        if (0, 0) in rows:
            for col in ("red_mean", "green_mean", "blue_mean", "nir_mean"):
                check(float(rows[(0, 0)][col]) == -999.0,
                      f"{mode}: fmt1-only cell {col}={rows[(0, 0)][col]} (expected -999)")

        # Shared cell (format-1 + format-8): stats ONLY from format-8 points
        if (1, 0) in rows:
            check(math.isclose(float(rows[(1, 0)]["red_mean"]), 1100.0),
                  f"{mode}: shared cell red_mean={rows[(1, 0)]['red_mean']} (expected 1100, no fake zeros)")
            check(math.isclose(float(rows[(1, 0)]["nir_mean"]), 7100.0),
                  f"{mode}: shared cell nir_mean={rows[(1, 0)]['nir_mean']} (expected 7100, no fake zeros)")
            check(math.isclose(float(rows[(1, 0)]["red_min"]), 1000.0),
                  f"{mode}: shared cell red_min={rows[(1, 0)]['red_min']} (expected 1000, not 0)")

        # Format-8-only cell
        if (2, 0) in rows:
            check(math.isclose(float(rows[(2, 0)]["red_mean"]), 2100.0),
                  f"{mode}: fmt8-only cell red_mean={rows[(2, 0)]['red_mean']} (expected 2100)")
            check(math.isclose(float(rows[(2, 0)]["nir_mean"]), 8100.0),
                  f"{mode}: fmt8-only cell nir_mean={rows[(2, 0)]['nir_mean']} (expected 8100)")

    print("All mixed point-format gridmetrics tests passed." if failures == 0 else f"{failures} failure(s).")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
