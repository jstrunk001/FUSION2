"""Checks what the point tools do with damaged and unreadable input files.

Makes damaged copies of two small point files (LAZ cut to half and to 80% of
its length, cut-off LAS, random bytes, an empty file, and a made-up COPC file cut short or with
bytes changed in the middle), runs the tools on them, and checks the exit
code, the files named, the point counts, and input_files.csv. It also checks
that undamaged input gives the same cells as a reference release, that a
raster that cannot be written gives a nonzero exit code, and the /cog option.

Usage:
    python test_damaged_input.py <folder of the built tools> <folder of example lidar files>
        <work folder> [<folder of a reference release's tools>]

The example folder is FUSION2-examples/data/raw/lidar and is only read. The
work folder is created if needed; damaged files are made only there, and
nothing in it is deleted by this script. Without the reference release, the
comparison with it is skipped, and the script says so.
"""
import csv
import random
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np
import rasterio

COLUMNS = ["path", "status", "points_expected", "points_read", "min_x", "min_y", "max_x", "max_y", "message"]
failures = []


def check(condition, text):
    print(("  ok    " if condition else "  FAIL  ") + text)
    if not condition:
        failures.append(text)


def run(exe, *args):
    """Run a tool and return its exit code and everything it printed."""
    result = subprocess.run([str(exe), *[str(arg) for arg in args]], capture_output=True, text=True, timeout=120)
    return result.returncode, result.stdout + result.stderr


def point_count(path):
    """The number of points a LAS or LAZ header states."""
    header = Path(path).read_bytes()[:375]
    count = struct.unpack_from("<I", header, 107)[0]
    if header[25] >= 4:
        count = struct.unpack_from("<Q", header, 247)[0] or count
    return count


def write_copc(source, target, chunk_size=50000):
    """Turn a LAZ file into one that LASReader treats as COPC.

    Adds the COPC header record and an index that gives each 50,000-point
    chunk one quarter of the area in turn. The quarters do not match the
    points; that does not matter for checking which chunks were read.
    """
    data = bytearray(Path(source).read_bytes())
    header_size = struct.unpack_from("<H", data, 94)[0]
    point_start, record_count = struct.unpack_from("<II", data, 96)
    max_x, min_x, max_y, min_y = struct.unpack_from("<4d", data, 179)
    table_start = struct.unpack_from("<q", data, point_start)[0]
    count = point_count(source)
    added = 54 + 160

    # the chunk entries: key, offset (only its order matters), size, points
    entries = b""
    chunk_count = (count + chunk_size - 1) // chunk_size
    for chunk_i in range(chunk_count):
        points = min(chunk_size, count - chunk_i * chunk_size)
        entries += struct.pack("<4iqii", 1, chunk_i % 2, (chunk_i // 2) % 2, 0, 1000 + chunk_i, 1, points)
    index_start = len(data) + added
    half_size = max(max_x - min_x, max_y - min_y) / 2 + 1
    info = struct.pack("<5dQQ", (min_x + max_x) / 2, (min_y + max_y) / 2, 0, half_size, 1, index_start, len(entries))
    record = struct.pack("<H16sHH32s", 0, b"copc", 1, 160, b"test") + info.ljust(160, b"\0")

    struct.pack_into("<II", data, 96, point_start + added, record_count + 1)
    struct.pack_into("<q", data, point_start, table_start + added)
    Path(target).write_bytes(bytes(data[:header_size]) + record + bytes(data[header_size:]) + entries)
    return chunk_count


def write_las14(target, wkt, start_shift=0):
    """Write a small LAS 1.4 file whose WKT is only in an extended record after the points.

    start_shift moves the position the header gives for that record; wkt=None writes no record.
    """
    count = 20000
    random_source = np.random.default_rng(3)
    points = np.zeros(count, dtype=np.dtype([("xyz", "<i4", 3), ("intensity", "<u2"), ("returns", "u1"), ("flags", "u1"),
                                             ("rest", "V4"), ("source", "<u2"), ("time", "<f8")]))
    points["xyz"] = random_source.integers(0, 20000, (count, 3))
    points["returns"] = 0x11
    header = bytearray(375)
    header[0:4] = b"LASF"
    struct.pack_into("<H", header, 6, 16)
    header[24:26] = bytes([1, 4])
    struct.pack_into("<HIIBH", header, 94, 375, 375, 0, 6, 30)
    struct.pack_into("<6d", header, 131, 0.01, 0.01, 0.01, 500000.0, 4500000.0, 0.0)
    struct.pack_into("<6d", header, 179, 500200.0, 500000.0, 4500200.0, 4500000.0, 200.0, 0.0)
    struct.pack_into("<Q", header, 247, count)
    record = b""
    if wkt is not None:
        text = wkt.encode() + b"\0"
        record = struct.pack("<H16sHQ32s", 0, b"LASF_Projection", 2112, len(text), b"") + text
        struct.pack_into("<QI", header, 235, 375 + 30 * count + start_shift, 1)
    Path(target).write_bytes(bytes(header) + points.tobytes() + record)


def read_bands(path):
    with rasterio.open(path) as src:
        return src.read(), src.descriptions, src.transform, src.crs


def same_raster(path_a, path_b):
    """Same cells, band names, and CRS; origins may differ by a micrometer.

    Two builds of the same source can round a converted extent differently in
    the last digit (about 0.000000001 m).
    """
    values_a, names_a, transform_a, crs_a = read_bands(path_a)
    values_b, names_b, transform_b, crs_b = read_bands(path_b)
    return (values_a.shape == values_b.shape and np.array_equal(values_a, values_b, equal_nan=True)
            and names_a == names_b and transform_a.almost_equals(transform_b, precision=1e-6) and crs_a == crs_b)


def read_input_csv(out_dir):
    with open(Path(out_dir) / "input_files.csv", newline="", encoding="utf-8") as src:
        reader = csv.DictReader(src)
        rows = {Path(row["path"]).name: row for row in reader}
        return reader.fieldnames, rows


def main():
    tools = Path(sys.argv[1])
    example_dir = Path(sys.argv[2])
    work = Path(sys.argv[3])
    reference = Path(sys.argv[4]) if len(sys.argv) > 4 else None
    good_laz = next(example_dir.glob("*.laz"))
    good_las = next(example_dir.glob("*.las"))

    # 1. the damaged copies, one folder for each case
    print("Making the input files")
    bad = work / "bad"
    bad.mkdir(parents=True, exist_ok=True)
    laz_bytes = good_laz.read_bytes()
    las_bytes = good_las.read_bytes()
    # LAZ stores points in chunks of 50,000. Half of this file ends inside the
    # first chunk, so no point can be read; 80% holds the first chunk whole.
    (bad / "half.laz").write_bytes(laz_bytes[:len(laz_bytes) // 2])
    (bad / "part.laz").write_bytes(laz_bytes[:len(laz_bytes) * 4 // 5])
    (bad / "cut.las").write_bytes(las_bytes[:len(las_bytes) // 2])
    (bad / "noise.laz").write_bytes(random.Random(1).randbytes(200000))
    (bad / "empty.laz").write_bytes(b"")
    mixed = work / "mixed"
    mixed.mkdir(exist_ok=True)
    (mixed / "good.laz").write_bytes(laz_bytes)
    for name in ["part.laz", "noise.laz", "empty.laz"]:
        (mixed / name).write_bytes((bad / name).read_bytes())
    good_only = work / "good_only"
    good_only.mkdir(exist_ok=True)
    (good_only / "good.laz").write_bytes(laz_bytes)
    good_count = point_count(good_laz)
    print(f"  {good_laz.name}: {good_count} points; {good_las.name}: {point_count(good_las)} points")

    # 2. gridmetrics on one file
    print("gridmetrics, one file")
    gridmetrics = tools / "gridmetrics.exe"
    options = ["/cellsize:20", "/zexact", "/threads:4"]
    for name, expected_code in [("half.laz", 2), ("part.laz", 2), ("cut.las", 2), ("noise.laz", 1), ("empty.laz", 1)]:
        out_dir = work / "single" / name.replace(".", "_")
        code, text = run(gridmetrics, bad / name, f"/outdir:{out_dir}", *options)
        check(code == expected_code, f"{name}: exit code {code}, expected {expected_code}")
        check(name in text, f"{name}: named in the messages")
        if expected_code == 2:
            check(f"of {point_count(bad / name)} points" in text, f"{name}: expected count is given")
            check(len(list(out_dir.glob("*.tif"))) == 1, f"{name}: the raster is still written")
    code, text = run(gridmetrics, good_laz, f"/outdir:{work / 'single' / 'good'}", *options)
    check(code == 0 and "damaged" not in text, f"undamaged file: exit code {code}, no damage named")

    # 3. gridmetrics on a folder: whole grid in memory, sliced into tiles, and tiled mode
    print("gridmetrics, folder")
    tiled = ["/tilesize:100,100", "/buffer:0"]
    modes = {"folder": [], "sliced": tiled, "tiled": tiled + ["/maxmem:0.000001"]}
    conversions = {"": [], "_converted": ["/outcrs:EPSG:5070"]}
    part_counts = set()
    for mode, mode_options in modes.items():
        for suffix, crs_options in conversions.items():
            out_dir = work / (mode + suffix)
            code, text = run(gridmetrics, mixed, f"/outdir:{out_dir}", *options, *mode_options, *crs_options)
            label = mode + suffix
            check(code == 2, f"{label}: exit code {code}, expected 2")
            check(("falling back to tiled" in text) == (mode == "tiled"), f"{label}: ran in the mode meant")
            columns, rows = read_input_csv(out_dir)
            check(columns == COLUMNS, f"{label}: input_files.csv columns")
            statuses = {name: row["status"] for name, row in rows.items()}
            check(statuses == {"good.laz": "ok", "part.laz": "damaged", "noise.laz": "unreadable",
                               "empty.laz": "unreadable"}, f"{label}: statuses {statuses}")
            check(int(rows["good.laz"]["points_read"]) == good_count, f"{label}: all points of the good file read")
            check(int(rows["part.laz"]["points_expected"]) == good_count, f"{label}: expected count of the cut file")
            part_counts.add(int(rows["part.laz"]["points_read"]))
            check(not list(out_dir.glob("*.partial")), f"{label}: no temporary files left")
            code, _ = run(gridmetrics, good_only, f"/outdir:{work / (label + '_good')}", *options, *mode_options,
                          *crs_options)
            check(code == 0, f"{label}: exit code {code} with only the good file")
    check(len(part_counts) == 1 and 0 < min(part_counts) < good_count,
          f"every mode read the same number of points of the cut file: {part_counts} of {good_count}")

    # 4. COPC: whole, cut short (its index, at the end, is lost), and with bytes changed in the middle
    print("COPC files")
    full_tiles = example_dir.parent / "lidar_full_tiles"
    large_laz = min(full_tiles.glob("*.laz"), key=lambda path: path.stat().st_size)
    copc_dirs = {}
    for name in ["whole", "cut", "changed"]:
        copc_dirs[name] = work / f"copc_{name}"
        copc_dirs[name].mkdir(exist_ok=True)
    chunk_count = write_copc(large_laz, copc_dirs["whole"] / "a.copc.laz")
    copc_bytes = bytearray((copc_dirs["whole"] / "a.copc.laz").read_bytes())
    (copc_dirs["cut"] / "a.copc.laz").write_bytes(copc_bytes[:len(copc_bytes) * 2 // 3])
    middle = len(copc_bytes) // 2
    copc_bytes[middle:middle + 400000] = random.Random(2).randbytes(400000)
    (copc_dirs["changed"] / "a.copc.laz").write_bytes(copc_bytes)
    copc_count = point_count(large_laz)
    for name, expected_status, expected_code in [("whole", "ok", 0), ("cut", "damaged", 2), ("changed", "damaged", 2)]:
        out_dir = work / f"copc_{name}_out"
        code, _ = run(gridmetrics, copc_dirs[name], f"/outdir:{out_dir}", "/cellsize:100", "/zexact")
        row = read_input_csv(out_dir)[1]["a.copc.laz"]
        check(code == expected_code and row["status"] == expected_status,
              f"COPC {name} ({chunk_count} chunks): exit code {code}, {row['status']}, "
              f"read {row['points_read']} of {row['points_expected']} {row['message']}")
        check((int(row["points_read"]) == copc_count) == (name == "whole"), f"COPC {name}: points read")

    # part of a whole COPC file: fewer points than the header states, and not damage
    values = [float(read_input_csv(work / "copc_whole_out")[1]["a.copc.laz"][key])
              for key in ["min_x", "min_y", "max_x", "max_y"]]
    span = (values[2] - values[0]) / 5
    extent = f"/extent:{values[0]},{values[1]},{values[0] + span},{values[1] + span}"
    code, _ = run(gridmetrics, copc_dirs["whole"], f"/outdir:{work / 'copc_part_out'}", "/cellsize:100", "/zexact", extent)
    row = read_input_csv(work / "copc_part_out")[1]["a.copc.laz"]
    check(code == 0 and row["status"] == "ok" and 0 < int(row["points_read"]) < copc_count,
          f"COPC read in part: exit code {code}, {row['status']}, read {row['points_read']}")

    # 5. the other point tools, each with a good file next to bad ones, a bad file alone, and a good file alone
    print("Other tools")
    other = work / "other"
    other.mkdir(exist_ok=True)
    commands = {
        "clipdata": lambda tag: [f"/output:{other / ('clip_' + tag + '.laz')}"],
        "filterdata": lambda tag: [f"/output:{other / ('filter_' + tag + '.laz')}"],
        "thindata": lambda tag: [f"/output:{other / ('thin_' + tag + '.laz')}", "/cellsize:5"],
        "returndensity": lambda tag: [f"/output:{other / ('density_' + tag + '.tif')}", "/cellsize:20"],
        "canopymodel": lambda tag: [f"/output:{other / ('chm_' + tag + '.tif')}", "/cellsize:5"],
        "cloudmetrics": lambda tag: [f"/output:{other / ('cloud_' + tag + '.csv')}"],
        "densitymetrics": lambda tag: [f"/outdir:{other}", f"/output:strata_{tag}", "/cellsize:20"],
        "groundfilter": lambda tag: [f"/output-raster:{other / ('ground_' + tag + '.tif')}", "/cellsize:5"],
        "catalog": lambda tag: [f"/output:{other / ('catalog_' + tag + '.csv')}"],
    }
    cases = [(mixed, "mixed", 2), (bad / "part.laz", "part", 2), (bad / "cut.las", "cut", 2),
             (bad / "noise.laz", "noise", 1), (good_laz, "good", 0)]

    def run_case(job):
        tool, (source, tag, expected_code) = job
        return tool, tag, expected_code, run(tools / f"{tool}.exe", source, *commands[tool](tag))

    with ThreadPoolExecutor(8) as pool:
        for tool, tag, expected_code, (code, text) in pool.map(run_case, [(t, c) for t in commands for c in cases]):
            is_named = expected_code == 0 or {"mixed": "part.laz", "part": "part.laz", "cut": "cut.las",
                                              "noise": "noise.laz"}[tag] in text
            check(code == expected_code and is_named, f"{tool} {tag}: exit code {code}, expected {expected_code}")
            if tag in ("part", "mixed"):
                check(f"read {min(part_counts)} of {good_count} points" in text, f"{tool} {tag}: point counts given")

    # 6. /strictinput stops the run with exit code 1
    print("/strictinput")
    for label, command in {
        "gridmetrics folder": [gridmetrics, mixed, f"/outdir:{work / 'strict'}", "/strictinput"],
        "gridmetrics one file": [gridmetrics, bad / "part.laz", f"/outdir:{work / 'strict'}", "/strictinput"],
        "filterdata": [tools / "filterdata.exe", mixed, f"/output:{work / 'strict.laz'}", "/strictinput"],
    }.items():
        code, text = run(*command)
        check(code == 1 and "/strictinput" in text, f"{label}: exit code {code}, expected 1")
    check(not list((work / "strict").glob("*.tif")), "no raster was written")

    # 7. rasters that cannot be written: a folder already has the file's name
    print("Rasters that cannot be written")
    blocked = {"folder": ("project_gridmetrics.tif", []), "sliced": ("tile_0001.tif", tiled),
               "tiled": ("tile_0001.tif", modes["tiled"])}
    for mode, (name, mode_options) in blocked.items():
        out_dir = work / f"blocked_{mode}"
        (out_dir / name / "inside").mkdir(parents=True, exist_ok=True)
        code, text = run(gridmetrics, good_only, f"/outdir:{out_dir}", *options, *mode_options)
        check(code != 0 and name in text, f"{mode}: exit code {code}, file named")
    out_dir = work / "blocked_single"
    (out_dir / f"{good_laz.stem}_gridmetrics.tif" / "inside").mkdir(parents=True, exist_ok=True)
    code, text = run(gridmetrics, good_laz, f"/outdir:{out_dir}", *options)
    check(code == 1, f"one file: exit code {code}, expected 1")

    # 8. /cog: the same cells, in the cloud-optimized layout
    print("/cog")
    cog_runs = {"folder": ([], ["project_gridmetrics.tif"]),
                "sliced": (tiled + ["/merge"], ["tile_0001.tif", "project_gridmetrics_merged.tif"]),
                "tiled": (modes["tiled"] + ["/merge"], ["tile_0001.tif", "project_gridmetrics_merged.tif"])}
    for mode, (mode_options, names) in cog_runs.items():
        plain_dir = work / f"plain_{mode}"
        cog_dir = work / f"cog_{mode}"
        plain_code, _ = run(gridmetrics, good_only, f"/outdir:{plain_dir}", *options, *mode_options)
        cog_code, text = run(gridmetrics, good_only, f"/outdir:{cog_dir}", *options, *mode_options, "/cog")
        check(plain_code == 0 and cog_code == 0, f"{mode}: exit codes {plain_code} and {cog_code}")
        check("Warning" not in text or "declare" in text, f"{mode}: no stray warnings")
        for name in names:
            if not (cog_dir / name).exists():
                check(False, f"{mode} {name}: written")
                continue
            with rasterio.open(cog_dir / name) as src:
                layout = src.tags(ns="IMAGE_STRUCTURE").get("LAYOUT")
            check(layout == "COG" and same_raster(plain_dir / name, cog_dir / name), f"{mode} {name}: COG, same cells")
        check(not list(cog_dir.glob("*.partial")), f"{mode}: no temporary files left")

    # 9. a coordinate system stored after the points (LAS 1.4)
    print("Coordinate system after the points")
    utm_wkt = rasterio.crs.CRS.from_epsg(26910).to_wkt()
    crs_cases = {"found": (utm_wkt, 0), "outside": (utm_wkt, 10**9), "none": (None, 0)}
    to_albers = ["/outcrs:EPSG:5070"]
    for name, (wkt, start_shift) in crs_cases.items():
        source = work / f"crs_{name}"
        source.mkdir(exist_ok=True)
        write_las14(source / "a.las", wkt, start_shift)
    for mode, mode_options in modes.items():
        out_dir = work / f"crs_out_{mode}"
        code, _ = run(gridmetrics, work / "crs_found", f"/outdir:{out_dir / 'found'}", *options, *mode_options, *to_albers)
        row = read_input_csv(out_dir / "found")[1]["a.las"]
        check(code == 0 and row["status"] == "ok" and float(row["min_x"]) < -1000000,
              f"{mode}: exit code {code}, converted, min_x {row['min_x']}")
        code, text = run(gridmetrics, work / "crs_outside", f"/outdir:{out_dir / 'outside'}", *options, *mode_options,
                         *to_albers)
        check(code != 0 and "a.las" in text and "/incrs" in text, f"{mode}, record outside the file: exit code {code}, named")
        code, text = run(gridmetrics, work / "crs_outside", f"/outdir:{out_dir / 'given'}", *options, *mode_options,
                         *to_albers, "/incrs:EPSG:26910")
        row = read_input_csv(out_dir / "given")[1]["a.las"]
        check(code == 2 and row["status"] == "damaged" and row["points_read"] == "20000",
              f"{mode}, record outside the file and /incrs: exit code {code}, {row['status']}, read {row['points_read']}")
        code, text = run(gridmetrics, work / "crs_none", f"/outdir:{out_dir / 'none'}", *options, *mode_options, *to_albers)
        row = read_input_csv(out_dir / "none")[1]["a.las"]
        check(code == 0 and "a.las declares no usable" in text and "no usable" in row["message"],
              f"{mode}, no coordinate system: exit code {code}, named")
    out_dir = work / "crs_single"
    code, _ = run(gridmetrics, work / "crs_found" / "a.las", f"/outdir:{out_dir / 'found'}", *options)
    with rasterio.open(next((out_dir / "found").glob("*.tif"))) as src:
        check(code == 0 and src.crs.to_epsg() == 26910, f"one file: exit code {code}, raster in {src.crs.to_string()[:20]}")
    code, text = run(gridmetrics, work / "crs_outside" / "a.las", f"/outdir:{out_dir / 'outside'}", *options, *to_albers)
    check(code == 1 and "a.las" in text and "/incrs" in text, f"one file, record outside the file: exit code {code}, named")

    # 10. undamaged input against the reference release
    print("Against the reference release")
    if reference is None:
        print("  SKIPPED: no reference release was given")
    else:
        both = work / "both_good"
        both.mkdir(exist_ok=True)
        (both / "a.laz").write_bytes(laz_bytes)
        (both / "b.las").write_bytes(las_bytes)
        sources = {"one_laz": (good_laz, []), "one_las": (good_las, []),
                   "one_band": (good_laz, ["/output-mode:singleband"]),
                   "converted": (good_laz, ["/outcrs:EPSG:5070"]),
                   "folder": (good_only, []), "sliced": (good_only, tiled + ["/merge"]),
                   "tiled": (good_only, modes["tiled"] + ["/merge"]),
                   "tiled_converted": (good_only, modes["tiled"] + ["/merge", "/outcrs:EPSG:5070"]),
                   "two_files": (both, ["/cellsize:500"]), "copc": (copc_dirs["whole"], ["/cellsize:100"])}
        for label, (source, more_options) in sources.items():
            new_dir = work / "new" / label
            old_dir = work / "old" / label
            arguments = [*options, "/strata:2,10,30", "/strataraster", *more_options]
            new_code, _ = run(gridmetrics, source, f"/outdir:{new_dir}", *arguments)
            old_code, _ = run(reference / "gridmetrics.exe", source, f"/outdir:{old_dir}", *arguments)
            new_names = sorted(path.name for path in new_dir.glob("*.tif"))
            old_names = sorted(path.name for path in old_dir.glob("*.tif"))
            is_same = new_names == old_names and len(new_names) > 0 and all(
                same_raster(new_dir / name, old_dir / name) for name in new_names)
            check(new_code == 0 and old_code == 0 and is_same, f"{label}: {len(new_names)} raster(s) identical")
        for tool, name in [("clipdata", "clip_good.laz"), ("filterdata", "filter_good.laz"), ("thindata", "thin_good.laz"),
                           ("cloudmetrics", "cloud_good.csv"), ("catalog", "catalog_good.csv"),
                           ("canopymodel", "chm_good.tif"), ("returndensity", "density_good.tif"),
                           ("groundfilter", "ground_good.tif"), ("densitymetrics", "strata_good_densitymetrics.tif")]:
            old_out = work / "old_other"
            old_out.mkdir(exist_ok=True)
            arguments = [argument.replace(str(other), str(old_out)) for argument in commands[tool]("good")]
            run(reference / f"{tool}.exe", good_laz, *arguments)
            if name.endswith(".tif"):
                is_same = same_raster(other / name, old_out / name)
            else:
                is_same = (other / name).read_bytes() == (old_out / name).read_bytes()
            check(is_same, f"{tool}: output identical")

    print(f"\n{len(failures)} failure(s)")
    for text in failures:
        print("  " + text)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
