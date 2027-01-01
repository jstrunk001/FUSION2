"""Checks that pipeline can be stopped, resumed, and changed without mixing results.

Makes small point files with known coordinate systems (terrain with conical
trees), runs pipeline on them, and confirms:

  force_stop      a run stopped by force and run again gives the same rasters
                  and tables as an uninterrupted run, and keeps finished tiles
  settings        a changed setting stops the run and is named; a later stage
                  can be added without redoing the earlier ones
  new_input       a new input file redoes only the tiles it touches, for a given
                  /extent and for fixed tiles; a moved grid is explained
  state_file      a cut-off last line is read correctly; a folder that cannot be
                  read is refused and left unchanged
  empty_tiles     tiles without points are no_data, not failures
  failures        an error in one tile is that tile's failure; an unreadable
                  input file gives exit code 2
  stop_and_plan   stop.request, /plan, one run at a time, /cleanup
  mixed_crs       files in two coordinate systems give the same rasters as the
                  same points already converted

Usage:
    python test_pipeline_resume.py <folder holding the built .exe files> <work folder> [check ...]

The work folder holds only this test's inputs and outputs. Each run uses a new
subfolder, and nothing is deleted. Needs numpy and rasterio. Takes about a minute.
"""
import csv
import json
import os
import struct
import subprocess
import sys
import time
from datetime import datetime
from pathlib import Path

import numpy as np
import rasterio
from rasterio.transform import from_origin
from rasterio.warp import transform as warp_transform

UTM = 26910            # NAD83 / UTM zone 10N, meters
STATE_PLANE = 2286     # NAD83 / Washington South, US survey feet; same datum as UTM above
FEET_PER_METER = 3937.0 / 1200.0
X0, Y0 = 500000.0, 5200000.0
FILE_SIZE = 100.0      # meters
EXE_DIR = None
WORK = None


# ---- making inputs ----

def terrain(x, y):
    return 100.0 + 5.0 * np.sin((x - X0) / 40.0) + 3.0 * np.cos((y - Y0) / 30.0)


def make_points(col, row, density=3.0, size=FILE_SIZE):
    """Ground points and conical trees in one file's square, in UTM meters."""
    rng = np.random.default_rng(1000 + 50 * col + row)
    count = int(size * size * density)
    x = X0 + col * FILE_SIZE + rng.uniform(0, size, count)
    y = Y0 + row * FILE_SIZE + rng.uniform(0, size, count)
    from_tree = np.hypot((x - X0) % 20.0 - 10.0, (y - Y0) % 20.0 - 10.0)
    height = np.where(rng.random(count) < 0.6, np.clip(18.0 - 4.0 * from_tree, 0.0, None), 0.0)
    return np.column_stack([x, y, terrain(x, y) + height])


def write_las(path, points, epsg):
    """Write an uncompressed LAS 1.2 file, point format 0, CRS as GeoTIFF keys."""
    keys = struct.pack("<16H", 1, 1, 0, 3, 1024, 0, 1, 1, 1025, 0, 1, 1, 3072, 0, 1, epsg)
    vlr = struct.pack("<H16sHH32s", 0, b"LASF_Projection", 34735, len(keys), b"") + keys
    scale = np.array([0.001, 0.001, 0.001])
    offset = np.floor(points.min(axis=0))
    stored = np.round((points - offset) / scale).astype("<i4")
    actual = stored * scale + offset
    records = np.zeros(len(points), dtype=np.dtype(
        [("xyz", "<i4", 3), ("intensity", "<u2"), ("returns", "u1"), ("cls", "u1"),
         ("angle", "i1"), ("user", "u1"), ("source", "<u2")]))
    records["xyz"] = stored
    records["returns"] = 1 | (1 << 3)
    records["cls"] = 1
    low, high = actual.min(axis=0), actual.max(axis=0)
    header = struct.pack("<4sHH16sBB32s32sHHHIIBHI5I", b"LASF", 0, 0, bytes(16), 1, 2, b"test", b"test", 1, 2026,
                         227, 227 + len(vlr), 1, 0, 20, len(points), len(points), 0, 0, 0, 0)
    header += struct.pack("<12d", *scale, *offset, high[0], low[0], high[1], low[1], high[2], low[2])
    assert len(header) == 227
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + vlr + records.tobytes())


def make_folder(name, cells, density=3.0):
    folder = WORK / name
    for col, row in cells:
        write_las(folder / f"points_c{col}_r{row}.las", make_points(col, row, density), UTM)
    return folder


# ---- running and reading ----

def command(source, out, *options):
    return [str(EXE_DIR / "pipeline.exe"), f"/input:{source}", f"/output:{out}", "/threads:8", *options]


def run(source, out, *options, expect=0):
    result = subprocess.run(command(source, out, *options), capture_output=True, text=True, timeout=300)
    text = result.stdout + result.stderr
    assert result.returncode == expect, f"exit code {result.returncode}, expected {expect}:\n{text[-3000:]}"
    return text


def read_state(out):
    """Current row of every tile and stage, and every complete row, as another program would read them."""
    path = out / "_processing" / "pipeline_state.csv"
    text = path.read_text(encoding="utf-8")
    lines = text[:text.rfind("\n") + 1].splitlines()
    rows = [row for row in csv.DictReader(lines) if None not in row.values()]
    return {(row["tile"], row["stage"]): row for row in rows}, rows


def read_info(out):
    return json.loads((out / "_processing" / "run_info.json").read_text(encoding="utf-8"))


def started_tiles(out, rows_before):
    """Tiles that were worked on after the first rows_before rows."""
    return {row["tile"] for row in read_state(out)[1][rows_before:]}


def tools_running_in(folder):
    """Process IDs of programs whose command line names a folder, including suspended ones."""
    query = (f"Get-CimInstance Win32_Process | Where-Object {{ $_.Name -notlike 'powershell*' -and "
             f"$_.CommandLine -like '*{folder}*' }} | ForEach-Object ProcessId")
    return subprocess.run(["powershell", "-NoProfile", "-Command", query], capture_output=True, text=True).stdout.split()


def assert_same_outputs(out_a, out_b, names):
    for name in names:
        if name.endswith(".csv"):
            assert (out_a / name).read_bytes() == (out_b / name).read_bytes(), f"{name} differs"
            continue
        with rasterio.open(out_a / name) as a, rasterio.open(out_b / name) as b:
            assert a.transform == b.transform and a.shape == b.shape and a.crs == b.crs, f"{name} grids differ"
            assert np.array_equal(a.read(), b.read(), equal_nan=True), f"{name} values differ"


def passed(text):
    print("PASS  " + text, flush=True)


# ---- checks ----

CHAIN = ["/pipeline:groundfilter,canopymodel,canopymaxima", "/cellsize:1", "/minht:2", "/buffer:10"]
CHAIN_OUTPUTS = ["groundfilter.vrt", "canopymodel.vrt", "canopymaxima_all.csv"]


def check_force_stop():
    source = make_folder("force_stop_in", [(c, r) for c in range(3) for r in range(3)])
    options = CHAIN + ["/tilesize:50,50"]
    whole, cut = WORK / "force_stop_whole", WORK / "force_stop_cut"
    run(source, whole, *options)

    # 1. stop the run by force once some tiles are finished and others are not
    process = subprocess.Popen(command(source, cut, *options), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    deadline = time.time() + 120
    done = set()
    while len(done) < 5:
        assert process.poll() is None and time.time() < deadline, "the run ended before it could be stopped"
        time.sleep(0.02)
        if (cut / "_processing" / "pipeline_state.csv").exists():
            done = {tile for (tile, stage), row in read_state(cut)[0].items()
                    if stage == "canopymaxima" and row["status"] == "done"}
    process.kill()
    process.wait()
    current, rows = read_state(cut)
    done = {tile for (tile, stage), row in current.items() if stage == "canopymaxima" and row["status"] == "done"}
    num_tiles = len(read_state(whole)[0]) // 4
    assert 0 < len(done) < num_tiles, f"{len(done)} of {num_tiles} tiles finished before the stop"
    assert read_info(cut)["state"] == "running", "a run stopped by force must still read as running"

    # 2. the tools it had started end with it
    time.sleep(1)
    left = tools_running_in(cut)
    assert not left, f"tools still exist after pipeline was stopped: {left}"

    # 3. run again: finished tiles are kept, and the results are the same
    run(source, cut, *options)
    redone = started_tiles(cut, len(rows))
    assert not (redone & done), f"finished tiles were redone: {sorted(redone & done)}"
    assert_same_outputs(whole, cut, CHAIN_OUTPUTS)
    assert read_info(cut)["state"] == "finished"
    passed(f"force_stop: stopped with {len(done)} of {num_tiles} tiles finished; the rerun did the other "
           f"{len(redone)} and its outputs equal the uninterrupted run's")


def check_settings():
    source = make_folder("settings_in", [(0, 0), (1, 0)])
    out = WORK / "settings_out"
    base = ["/tilesize:100,100", "/buffer:10", f"/extent:{X0:.0f},{Y0:.0f},{X0 + 200:.0f},{Y0 + 100:.0f}"]
    run(source, out, "/tool:canopymodel", "/cellsize:5", *base)
    raster = out / "_processing" / "tile_0001" / "canopymodel.tif"
    before = raster.read_bytes()
    info_before = read_info(out)
    rows_before = len(read_state(out)[1])

    # 1. another cell size stops the run, names the setting, and changes nothing
    text = run(source, out, "/tool:canopymodel", "/cellsize:2.5", *base, expect=1)
    assert "cellsize: was 5, now 2.5" in text and "/rebuild" in text, text
    assert raster.read_bytes() == before and read_info(out) == info_before and len(read_state(out)[1]) == rows_before
    text = run(source, out, "/tool:canopymodel", "/cellsize:5", base[0], "/buffer:20", base[2], expect=1)
    assert "buffer: was 10, now 20" in text, text
    passed("settings: /cellsize and /buffer changes stop the run, are named with both values, and change nothing")

    # 2. the same value written another way is not a change
    run(source, out, "/tool:canopymodel", "/cellsize:5.0", *base)
    assert len(read_state(out)[1]) == rows_before

    # 3. a later stage runs alone
    run(source, out, "/pipeline:canopymodel,canopymaxima", "/cellsize:5", "/minht:2", *base)
    assert {row["stage"] for row in read_state(out)[1][rows_before:]} == {"canopymaxima"}
    text = run(source, out, "/pipeline:canopymodel,canopymaxima", "/cellsize:5", "/minht:3", *base, expect=1)
    assert "minht: was 2, now 3" in text and "affected: canopymaxima\n" in text, text
    passed("settings: an added stage runs without redoing earlier ones, and its own setting is checked")

    # 4. /rebuild on some tiles must not mix settings; /rebuild on all of them works
    run(source, out, "/tool:canopymodel", "/cellsize:2.5", *base, "/rebuild", "/tiles:tile_0001", expect=1)
    run(source, out, "/tool:canopymodel", "/cellsize:2.5", *base, "/rebuild")
    with rasterio.open(out / "canopymodel.vrt") as rebuilt:
        assert rebuilt.res == (2.5, 2.5)
    fresh = WORK / "settings_fresh"
    run(source, fresh, "/tool:canopymodel", "/cellsize:2.5", *base)
    assert_same_outputs(out, fresh, ["canopymodel.vrt"])

    # 5. a replaced ground raster is a change too
    ground = WORK / "settings_ground.tif"
    write_ground(ground, UTM, 100.0)
    run(source, WORK / "settings_ground", "/tool:canopymodel", "/cellsize:5", f"/ground:{ground}", *base)
    write_ground(ground, UTM, 101.0)
    os.utime(ground, (time.time() + 5, time.time() + 5))
    text = run(source, WORK / "settings_ground", "/tool:canopymodel", "/cellsize:5", f"/ground:{ground}", *base, expect=1)
    assert "ground: was" in text, text
    passed("settings: /rebuild equals a fresh run, /rebuild on some tiles is refused, a replaced /ground is noticed")


def check_new_input():
    cells = [(0, 0), (1, 0), (2, 0), (0, 1), (1, 1)]   # (2, 1) comes later
    extent = f"/extent:{X0:.0f},{Y0:.0f},{X0 + 300:.0f},{Y0 + 200:.0f}"
    options = CHAIN + ["/tilesize:50,50"]

    # 1. a given extent: only tiles that reach the new file are redone
    source = make_folder("new_input_in", cells)
    out = WORK / "new_input_out"
    run(source, out, *options, extent)
    rows_before = len(read_state(out)[1])
    write_las(source / "points_c2_r1.las", make_points(2, 1), UTM)
    run(source, out, *options, extent)
    redone = started_tiles(out, rows_before)
    with open(out / "_processing" / "tiles.csv") as tiles_file:
        touched = {row["tile"] for row in csv.DictReader(tiles_file)
                   if float(row["max_x"]) + 10 >= X0 + 200 and float(row["max_y"]) + 10 >= Y0 + 100}
    assert redone == touched, f"redone {sorted(redone)}, touched {sorted(touched)}"
    fresh = WORK / "new_input_fresh"
    run(source, fresh, *options, extent)
    assert_same_outputs(out, fresh, CHAIN_OUTPUTS)
    passed(f"new_input: a new file redid the {len(redone)} of 24 tiles it touches, and the outputs equal a fresh run's")

    # 2. no extent: the grid would move, so the run stops and says how to go on
    source = make_folder("moved_in", [(1, 0)])
    out = WORK / "moved_out"
    run(source, out, *options)
    write_las(source / "points_c0_r0.las", make_points(0, 0), UTM)
    text = run(source, out, *options, expect=1)
    old_extent = read_info(out)["settings"]["extent"]
    assert f"/extent:{old_extent}" in text and "/tileorigin" in text, text
    rows_before = len(read_state(out)[1])
    run(source, out, *options, f"/extent:{old_extent}")
    assert 0 < len(started_tiles(out, rows_before)) < 4
    passed("new_input: a grid moved by a new file stops with an explanation, and the suggested /extent works")

    # 3. fixed tiles: the project grows and finished tiles are kept
    source = make_folder("fixed_in", [(1, 0)])
    out = WORK / "fixed_out"
    fixed = options + ["/tileorigin:0,0"]
    run(source, out, *fixed)
    names_before = {tile for tile, _ in read_state(out)[0]}
    rows_before = len(read_state(out)[1])
    write_las(source / "points_c2_r0.las", make_points(2, 0), UTM)
    run(source, out, *fixed)
    redone = started_tiles(out, rows_before)
    kept = names_before - redone
    assert names_before == {f"tile_c{c}_r{r}" for c in (10002, 10003) for r in (104000, 104001)}, names_before
    assert kept == {"tile_c10002_r104000", "tile_c10002_r104001"}, kept
    fresh = WORK / "fixed_fresh"
    run(source, fresh, *fixed)
    assert_same_outputs(out, fresh, CHAIN_OUTPUTS)
    run(source, WORK / "fixed_bad", "/tool:canopymodel", "/cellsize:3", "/tilesize:50,50", "/tileorigin:0,0", expect=1)
    passed("new_input: fixed tiles keep their names when the project grows; a tile size that cuts cells is refused")


def check_state_file():
    source = make_folder("state_in", [(0, 0)])
    out = WORK / "state_out"
    options = ["/tool:canopymodel", "/cellsize:1", "/tilesize:50,50", "/buffer:10"]
    run(source, out, *options)
    path = out / "_processing" / "pipeline_state.csv"
    fresh = {name: (out / name).read_bytes() for name in ["canopymodel.vrt"]}

    # 1. cut the last line in the middle: that one result is redone
    data = path.read_bytes().rstrip(b"\n")
    path.write_bytes(data[:data.rfind(b"\n") + 30])
    current, rows = read_state(out)
    unfinished = {tile for (tile, stage), row in current.items() if row["status"] == "running"}
    assert len(unfinished) == 1
    run(source, out, *options)
    with open(path, newline="") as state_file:
        last = {(r["tile"], r["stage"]): r["status"] for r in csv.DictReader(state_file)}
    assert {v for k, v in last.items() if k[1] in ("clip", "canopymodel") and k[0].startswith("tile_")} == {"done"}, last
    assert (out / "canopymodel.vrt").read_bytes() == fresh["canopymodel.vrt"]
    passed("state_file: after a cut-off last line only that tile is redone, and the file stays readable")

    # 2. a folder that cannot be read: refused, and nothing in it changes, even with /rebuild
    for name, content in [("pipeline_state.csv", "tile,stage,status\ntile_0001,clip,done\n"), ("run_info.json", "{ broken")]:
        folder = WORK / f"unreadable_{name}" / "_processing"
        folder.mkdir(parents=True)
        (folder / name).write_text(content)
        for extra in ([], ["/rebuild"]):
            text = run(source, folder.parent, *options, *extra, expect=1)
            assert name in text and "Nothing was changed" in text, text
            assert [p.name for p in folder.iterdir()] == [name] and (folder / name).read_text() == content
    passed("state_file: an unreadable run folder is named, refused, and left unchanged")


def check_empty_tiles():
    # an L-shaped project with a gap: some tiles have no file, one is reached only through its buffer
    source = WORK / "empty_in"
    write_las(source / "a.las", make_points(0, 0), UTM)
    write_las(source / "b.las", make_points(3, 2), UTM)
    out = WORK / "empty_out"
    options = CHAIN + ["/tilesize:50,50"]
    run(source, out, *options)
    current, rows = read_state(out)
    empty = {tile for (tile, stage), row in current.items() if row["status"] == "no_data"}
    statuses = {row["status"] for row in current.values()}
    with open(out / "_processing" / "tiles.csv") as tiles_file:
        num_tiles = sum(1 for _ in csv.DictReader(tiles_file))
    assert num_tiles == 48 and len(empty) == 40 and statuses == {"done", "no_data"}, (num_tiles, len(empty), statuses)
    messages = {row["message"] for row in current.values() if row["status"] == "no_data"}
    assert messages == {"no input file covers the tile", "no points in the tile"}, messages

    # not tried again, and not taken for failures
    run(source, out, *options)
    assert len(read_state(out)[1]) == len(rows)
    assert "no failed tiles" in run(source, out, *options, "/retryfailed")
    passed("empty_tiles: 40 of 48 tiles are no_data, the run exits 0, and a rerun leaves them alone")


def check_failures():
    source = make_folder("failures_in", [(0, 0)])
    options = ["/tool:canopymodel", "/cellsize:1", "/tilesize:50,50", "/buffer:10"]

    # 1. a file where a tile's folder should be raises an error inside that tile
    out = WORK / "failures_out"
    (out / "_processing").mkdir(parents=True)
    blocker = out / "_processing" / "tile_0002"
    blocker.write_text("in the way")
    run(source, out, *options, expect=2)
    current, rows = read_state(out)
    assert current[("tile_0002", "clip")]["status"] == "failed" and current[("tile_0002", "clip")]["message"]
    assert all(current[(f"tile_000{i}", "canopymodel")]["status"] == "done" for i in (1, 3, 4))
    assert read_info(out)["state"] == "finished_with_failures"
    blocker.rename(out / "moved_aside")
    run(source, out, *options, "/retryfailed")
    assert started_tiles(out, len(rows)) == {"tile_0002"} and read_info(out)["state"] == "finished"
    passed("failures: an error in one tile is recorded there, the other tiles finish, and /retryfailed repairs it")

    # 2. an input file that is not a point file
    (source / "not_points.laz").write_bytes(b"this is not a LAZ file" * 50)
    out = WORK / "unreadable_input_out"
    text = run(source, out, *options, expect=2)
    assert "not_points.laz" in text
    with open(out / "_processing" / "input_files.csv") as files:
        found = {Path(row["path"]).name: row for row in csv.DictReader(files)}
    assert found["not_points.laz"]["status"] == "unreadable"
    assert found["points_c0_r0.las"]["status"] == "ok" and found["points_c0_r0.las"]["points_expected"] == "30000"
    passed("failures: an unreadable input file is listed and gives exit code 2")


def check_stop_and_plan():
    source = make_folder("stop_in", [(c, r) for c in range(3) for r in range(2)])
    options = CHAIN + ["/tilesize:50,50"]
    out = WORK / "stop_out"

    # 1. a plan processes nothing
    text = run(source, out, *options, "/plan")
    assert "24 tile(s), 24 with input; 0 finished, 24 to process" in text, text
    info = read_info(out)
    assert info["state"] == "planned" and info["stages"][0] == "clip" and info["grid"]["tile_size_x"] == 50
    assert not (out / "_processing" / "pipeline_state.csv").exists()

    # 2. a second run in the same folder is refused; a stop request ends the first
    process = subprocess.Popen(command(source, out, *options), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    while not (out / "_processing" / "pipeline_state.csv").exists():
        assert process.poll() is None
        time.sleep(0.02)
    assert "another pipeline run" in run(source, out, *options, expect=1)
    (out / "_processing" / "stop.request").write_text("")
    assert process.wait(timeout=120) == 3
    current, rows = read_state(out)
    finished = {tile for (tile, stage) in current if stage == "canopymaxima"}
    assert read_info(out)["state"] == "stopped" and not (out / "_processing" / "stop.request").exists()
    assert {row["status"] for row in current.values()} == {"done"} and 0 < len(finished) < 24, len(finished)
    assert len(current) == 4 * len(finished), "a started tile was not finished"

    # 3. the same command goes on, and equals a run that was never stopped
    run(source, out, *options)
    whole = WORK / "stop_whole"
    run(source, whole, *options)
    assert_same_outputs(whole, out, CHAIN_OUTPUTS)
    passed(f"stop_and_plan: /plan lists 24 tiles; stop.request ended the run with {len(finished)} whole tiles and "
           "exit code 3; the rerun equals an unstopped run")

    # 4. /cleanup keeps tiles that a virtual raster still reads
    run(source, out, *options, "/cleanup")
    assert (out / "_processing").exists()
    run(source, out, *options, "/cleanup", "/merge")
    assert not (out / "_processing").exists() and (out / "canopymodel_merged.tif").exists()
    passed("stop_and_plan: /cleanup needs /merge before it removes the only copy of the rasters")


def write_ground(path, epsg, height=None):
    """A ground raster of the test terrain (or one flat height) in the given system and its height unit."""
    unit = FEET_PER_METER if epsg == STATE_PLANE else 1.0
    center_x, center_y = warp_transform(f"EPSG:{UTM}", f"EPSG:{epsg}", [X0 + 100], [Y0 + 50])
    size = 500
    left, top = center_x[0] - size * unit / 2, center_y[0] + size * unit / 2
    cols, rows = np.meshgrid(np.arange(size) + 0.5, np.arange(size) + 0.5)
    x, y = warp_transform(f"EPSG:{epsg}", f"EPSG:{UTM}", (left + cols * unit).ravel(), (top - rows * unit).ravel())
    values = terrain(np.array(x), np.array(y)) if height is None else np.full(size * size, height)
    with rasterio.open(path, "w", driver="GTiff", width=size, height=size, count=1, dtype="float32",
                       crs=f"EPSG:{epsg}", transform=from_origin(left, top, unit, unit), nodata=-9999.0) as raster:
        raster.write((values * unit).reshape(size, size).astype("float32"), 1)


def compare_rasters(path_a, path_b):
    """Median and largest difference, percent of cells within 0.02, and percent with data in only one raster."""
    with rasterio.open(path_a) as a, rasterio.open(path_b) as b:
        assert a.crs == b.crs and a.shape == b.shape, (a.crs, b.crs, a.shape, b.shape)
        assert np.allclose(a.transform, b.transform, atol=0.01), "grids differ by more than 1 cm"
        values_a, values_b = a.read(1, masked=True).filled(np.nan), b.read(1, masked=True).filled(np.nan)
    one_sided = np.mean(np.isnan(values_a) != np.isnan(values_b)) * 100
    difference = np.abs(values_a - values_b)
    difference = difference[~np.isnan(difference)]
    return np.median(difference), difference.max(), np.mean(difference <= 0.02) * 100, one_sided


def check_mixed_crs():
    # 1. the same points twice: all in UTM, and with one file in state plane feet
    cells = [(0, 0), (1, 0), (2, 0)]
    converted = make_folder("crs_converted_in", cells)
    mixed = make_folder("crs_mixed_in", cells[:2])
    points = make_points(2, 0)
    x, y = warp_transform(f"EPSG:{UTM}", f"EPSG:{STATE_PLANE}", points[:, 0], points[:, 1])
    write_las(mixed / "points_c2_r0.las", np.column_stack([x, y, points[:, 2] * FEET_PER_METER]), STATE_PLANE)
    options = ["/pipeline:groundfilter,canopymodel", "/cellsize:2", "/tilesize:60,60", "/buffer:10",
               f"/extent:{X0:.0f},{Y0:.0f},{X0 + 300:.0f},{Y0 + 100:.0f}"]
    run(converted, WORK / "crs_converted_out", *options)
    text = run(mixed, WORK / "crs_mixed_out", *options)
    assert "converted" in text
    for name in ("groundfilter.vrt", "canopymodel.vrt"):
        median, largest, within, one_sided = compare_rasters(WORK / "crs_converted_out" / name, WORK / "crs_mixed_out" / name)
        assert median < 0.002 and within > 98.5 and one_sided < 0.5, (name, median, largest, within, one_sided)
        with rasterio.open(WORK / "crs_mixed_out" / name) as raster:
            assert raster.crs.to_epsg() == UTM, raster.crs
        passed(f"mixed_crs: {name} from mixed files matches converted input: median difference {median:.4f} m, "
               f"largest {largest:.3f} m, {within:.1f}% of cells within 0.02 m, {one_sided:.2f}% with data in only one")

    # 2. a majority in UTM, asked for in state plane: every file is converted
    run(mixed, WORK / "crs_out_option", "/tool:canopymodel", "/cellsize:5", "/tilesize:300,300", "/buffer:30", f"/outcrs:EPSG:{STATE_PLANE}")
    with rasterio.open(WORK / "crs_out_option" / "canopymodel.vrt") as raster:
        heights = raster.read(1, masked=True)
        assert raster.crs.to_epsg() == STATE_PLANE and 300 < heights.min() and heights.max() < 420, (heights.min(), heights.max())
    passed("mixed_crs: /outcrs gives state plane rasters with heights in feet")

    # 3. ground raster in another system: gridmetrics converts, canopymodel is stopped
    ground_utm, ground_feet = WORK / "ground_utm.tif", WORK / "ground_feet.tif"
    write_ground(ground_utm, UTM)
    write_ground(ground_feet, STATE_PLANE)
    grid = ["/cellsize:5", "/tilesize:60,60", "/buffer:10", "/minht:2", options[-1]]
    text = run(mixed, WORK / "crs_refused", "/tool:canopymodel", f"/ground:{ground_feet}", *grid, expect=1)
    assert "canopymodel does not convert" in text, text
    run(mixed, WORK / "crs_ground_utm", "/tool:gridmetrics", f"/ground:{ground_utm}", *grid)
    run(mixed, WORK / "crs_ground_feet", "/tool:gridmetrics", f"/ground:{ground_feet}", *grid)
    with rasterio.open(WORK / "crs_ground_feet" / "gridmetrics.vrt") as raster:
        names = list(raster.descriptions)
    with rasterio.open(WORK / "crs_ground_utm" / "gridmetrics.vrt") as a, rasterio.open(WORK / "crs_ground_feet" / "gridmetrics.vrt") as b:
        band = next(i for i, n in enumerate(names, 1) if n and "max" in n.lower())
        difference = np.abs(a.read(band, masked=True) - b.read(band, masked=True))
    assert np.ma.median(difference) < 0.05 and difference.max() < 0.5, (np.ma.median(difference), difference.max())
    passed(f"mixed_crs: gridmetrics {names[band - 1]} with a ground raster in feet: median difference {np.ma.median(difference):.3f} m, "
           f"largest {difference.max():.3f} m from the one in meters; canopymodel refuses it")


CHECKS = {"force_stop": check_force_stop, "settings": check_settings, "new_input": check_new_input,
          "state_file": check_state_file, "empty_tiles": check_empty_tiles, "failures": check_failures,
          "stop_and_plan": check_stop_and_plan, "mixed_crs": check_mixed_crs}


def main():
    global EXE_DIR, WORK
    EXE_DIR = Path(sys.argv[1]).resolve()
    WORK = Path(sys.argv[2]).resolve() / datetime.now().strftime("run_%Y%m%d_%H%M%S_%f")
    WORK.mkdir(parents=True)
    names = sys.argv[3:] or list(CHECKS)
    num_failed = 0
    for name in names:
        try:
            CHECKS[name]()
        except (AssertionError, OSError, KeyError, subprocess.TimeoutExpired, rasterio.errors.RasterioError) as problem:
            num_failed += 1
            print(f"FAIL  {name}: {type(problem).__name__}: {problem}", flush=True)
    print("ALL CHECKS PASSED" if num_failed == 0 else f"{num_failed} CHECK(S) FAILED")
    return 1 if num_failed else 0


if __name__ == "__main__":
    sys.exit(main())
