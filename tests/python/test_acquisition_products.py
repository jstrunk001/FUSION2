"""End-to-end test of qareport, flightlines, and intensityimage.

Usage: python test_acquisition_products.py <folder of FUSION2 programs> <new work folder>

Writes small made-up LAS files whose right answers are known, runs the
programs, and compares. Covers a folder that mixes coordinate systems, feet and
meters, thread counts, files without GPS time, and damaged files. Needs numpy
and rasterio. Nothing is deleted, so give a work folder that does not exist yet.
"""
import csv
import math
import sqlite3
import struct
import subprocess
import sys
from pathlib import Path

import numpy
import rasterio
import rasterio.transform
import rasterio.warp
from rasterio.crs import CRS

UTM = "EPSG:26910"            # meters
STATE_PLANE = "EPSG:2286"     # Washington South, US survey feet, same datum
FEET = 3937.0 / 1200.0        # US survey feet in a meter
WEST, SOUTH = 500000.0, 5200000.0

failures = 0


def check(condition, text):
    global failures
    if not condition:
        failures += 1
    print(("  ok    " if condition else "  FAIL  ") + text)


def write_las(path, points, epsg, has_time=True):
    """LAS 1.4 with point format 1 (or 0 without GPS time) and a WKT coordinate system."""
    flat_scale = 0.0001 if epsg != "EPSG:4326" else 1e-9
    scales = [flat_scale, flat_scale, 0.0001]
    offsets = [math.floor(points[name].min()) for name in "xyz"]
    record = [("x", "<i4"), ("y", "<i4"), ("z", "<i4"), ("intensity", "<u2"), ("returns", "u1"), ("class", "u1"),
              ("angle", "i1"), ("user", "u1"), ("source", "<u2")] + ([("time", "<f8")] if has_time else [])
    data = numpy.zeros(len(points["x"]), dtype=record)
    for name, offset, scale in zip("xyz", offsets, scales):
        data[name] = numpy.round((points[name] - offset) / scale)
    data["intensity"], data["class"], data["source"] = points["intensity"], points["class"], points["source"]
    data["returns"] = points["return"] | (2 << 3)
    if has_time:
        data["time"] = points["time"]
    wkt = CRS.from_string(epsg).to_wkt().encode() + b"\0"
    vlr = struct.pack("<H16sHH32s", 0, b"LASF_Projection", 2112, len(wkt), b"") + wkt
    header = struct.pack("<4sHHIHH8sBB32s32sHHHIIBHI5I", b"LASF", 0, 16, 0, 0, 0, b"", 1, 4, b"", b"test", 1, 2026, 375,
                         375 + len(vlr), 1, 1 if has_time else 0, data.itemsize, len(data), *([0] * 5))
    header += struct.pack("<6d", *scales, *offsets)
    for name in "xyz":
        header += struct.pack("<2d", points[name].max(), points[name].min())
    header += struct.pack("<QQIQ15Q", 0, 0, 0, len(data), *([0] * 15))
    assert len(header) == 375
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + vlr + data.tobytes())


def make_points(west, width, seed):
    """Three flightlines over a strip 100 m tall. No point is within 2 cm of a 1 m cell edge."""
    random = numpy.random.default_rng(seed)
    count = int(width * 100 * 9)
    inside = lambda size: numpy.floor(random.uniform(0, size, count)) + random.uniform(0.02, 0.98, count)
    points = {
        "x": west + inside(width), "y": SOUTH + inside(100), "z": 100 + random.uniform(0, 30, count),
        "intensity": random.integers(1, 60000, count), "return": random.choice([1, 1, 1, 2], count),
        "class": random.choice([1, 2, 7], count, p=[0.6, 0.38, 0.02]), "source": random.choice([4, 5, 700], count, p=[0.6, 0.39, 0.01]),
    }
    points["time"] = 1000.0 + (points["y"] - SOUTH) / 50.0
    return points


def to_state_plane(points):
    x, y = rasterio.warp.transform(UTM, STATE_PLANE, points["x"], points["y"])
    return {**points, "x": numpy.array(x), "y": numpy.array(y), "z": points["z"] * FEET}


def write_ground(path, epsg, west, south, size, cell, height):
    with rasterio.open(path, "w", driver="GTiff", width=size, height=size, count=1, dtype="float32", crs=epsg, nodata=-9999,
                       transform=rasterio.transform.from_origin(west, south + size * cell, cell, cell)) as raster:
        raster.write(numpy.full((1, size, size), height, dtype="float32"))


def expected_grid(points, cell, keep, width=60):
    """Counts of the kept points on a grid that starts at WEST, SOUTH, and the cell of each."""
    col = ((points["x"][keep] - WEST) // cell).astype(int)
    row = ((SOUTH + 100 - points["y"][keep]) // cell).astype(int)
    shape = (int(100 / cell), int(width / cell))
    return shape, row * shape[1] + col


def read(path):
    with rasterio.open(path) as raster:
        return raster.read(1, masked=True).filled(numpy.nan), raster.transform, raster.crs


def read_like(path, reference_path, empty):
    """A raster cut to the area of another one. Converted files get a few more cells around
    them, because the corners of a turned rectangle reach further; those must be empty."""
    values, transform, _ = read(path)
    reference, reference_transform, _ = read(reference_path)
    col = round((reference_transform.c - transform.c) / transform.a)
    row = round((transform.f - reference_transform.f) / transform.a)
    inside = values[row:row + reference.shape[0], col:col + reference.shape[1]].copy()
    values[row:row + reference.shape[0], col:col + reference.shape[1]] = empty
    check(bool(numpy.all(numpy.isnan(values) if numpy.isnan(empty) else values == empty)), Path(path).name + ": nothing outside the points")
    return inside


def main():
    programs, work = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    work.mkdir(parents=True, exist_ok=False)

    def run(name, *arguments, expect=0):
        result = subprocess.run([str(programs / f"{name}.exe"), *map(str, arguments)], capture_output=True, text=True, timeout=120, cwd=work)
        if result.returncode != expect:
            check(False, f"{name} {' '.join(map(str, arguments))}: exit code {result.returncode}, expected {expect}\n{result.stdout}{result.stderr}")
        return result.stdout + result.stderr

    # 1. the same two strips, once all in meters and once with the second in feet
    first, second = make_points(WEST, 30, 1), make_points(WEST + 30, 30, 2)
    points = {name: numpy.concatenate([first[name], second[name]]) for name in first}
    write_las(work / "meters" / "a.las", first, UTM)
    write_las(work / "meters" / "b.las", second, UTM)
    write_las(work / "mixed" / "a.las", first, UTM)
    write_las(work / "mixed" / "b.las", to_state_plane(second), STATE_PLANE)
    write_ground(work / "ground.tif", UTM, WEST - 10, SOUTH - 10, 120, 1.0, 105.0)

    # 2. qareport against counts made here
    print("qareport")
    run("qareport", work / "meters", "/outdir:" + str(work / "qa"), "/threads:6", "/target:6.7")
    used = points["class"] != 7
    shape, cells = expected_grid(points, 10.0, used & (points["return"] == 1))
    pulses = numpy.bincount(cells, minlength=shape[0] * shape[1]).reshape(shape)
    density, transform, crs = read(work / "qa" / "PulseDensity_10m.tif")
    check(density.shape == shape and transform.c == WEST and transform.f == SOUTH + 100 and crs == CRS.from_string(UTM), "grid and coordinate system")
    check(numpy.allclose(density, pulses / 100.0), "pulse density")
    shape2, cells = expected_grid(points, 2.0, points["class"] == 2)
    ground = numpy.bincount(cells, minlength=shape2[0] * shape2[1]).reshape(shape2)
    check(numpy.array_equal(read(work / "qa" / "GroundReturns_2m.tif")[0], ground), "ground returns")
    lines = sum(numpy.bincount(expected_grid(points, 10.0, used & (points["source"] == source))[1], minlength=shape[0] * shape[1]) > 0
                for source in (4, 5, 700)).reshape(shape)
    check(numpy.array_equal(read(work / "qa" / "Flightlines_10m.tif")[0], lines), "flightline count")
    with open(work / "qa" / "qa_summary.csv", newline="") as table:
        summary = {row["metric"]: float(row["value"]) for row in csv.DictReader(table)}
    interior = numpy.zeros(shape, dtype=bool)
    interior[1:-1, 1:-1] = True
    check(summary["interior_data_cells"] == interior.sum(), "interior cells")
    check(summary["pulse_density_compliant_cells"] == (pulses[interior] >= 670 * 0.99).sum() and 0 < summary["pulse_density_compliant_cells"] < interior.sum(), "cells that meet the target")
    check(summary["ground_void_cells"] == (ground[5:-5, 5:-5] == 0).sum(), "ground voids")
    check(summary["multi_flightline_cells"] == (lines >= 2).sum(), "cells with several flightlines")

    # 3. one strip in another coordinate system and unit gives the same rasters
    print("mixed coordinate systems")
    run("qareport", work / "mixed", "/outcrs:" + UTM, "/outdir:" + str(work / "qa_mixed"), "/target:6.7")
    for name in ("PulseDensity_10m.tif", "GroundReturns_2m.tif", "Flightlines_10m.tif"):
        converted = read_like(work / "qa_mixed" / name, work / "qa" / name, numpy.nan if name.startswith("Flight") else 0)
        check(numpy.array_equal(converted, read(work / "qa" / name)[0], equal_nan=True), name + " is the same")
    check((work / "qa" / "qa_summary.csv").read_text() == (work / "qa_mixed" / "qa_summary.csv").read_text(), "summary table is the same")
    message = run("qareport", work / "mixed", "/outdir:" + str(work / "qa_common"), "/target:6.7")
    check("2 different coordinate system(s)" in message and "/outcrs" in message, "without /outcrs the mix is reported and converted to one system")

    # 4. intensity, with and without a height cutoff
    print("intensityimage")
    height = points["z"] - 105.0
    for name, options, keep in (("all", [], used), ("cut", ["/ground:" + str(work / "ground.tif"), "/minht:2"], used & (height >= 2))):
        shape1, cells = expected_grid(points, 1.0, keep)
        count = numpy.bincount(cells, minlength=shape1[0] * shape1[1])
        total = numpy.bincount(cells, weights=points["intensity"][keep], minlength=shape1[0] * shape1[1])
        mean = numpy.where(count > 0, total / numpy.maximum(count, 1), numpy.nan).reshape(shape1)
        run("intensityimage", work / "meters", "/output:" + str(work / f"{name}.tif"), *options)
        run("intensityimage", work / "mixed", "/outcrs:" + UTM, "/output:" + str(work / f"{name}_mixed.tif"), *options)
        check(numpy.allclose(read(work / f"{name}.tif")[0], mean, rtol=1e-6, equal_nan=True), f"mean intensity, {name}")
        check(numpy.allclose(read_like(work / f"{name}_mixed.tif", work / f"{name}.tif", numpy.nan), mean, rtol=1e-6, equal_nan=True), f"mean intensity from mixed files, {name}")

    # 5. the same answer, to the byte, whatever the thread count
    print("thread counts")
    for threads in (1, 6):
        run("qareport", work / "meters", f"/outdir:{work / f'qa_t{threads}'}", f"/threads:{threads}")
        run("intensityimage", work / "meters", f"/output:{work / f'int_t{threads}.tif'}", f"/threads:{threads}")
        run("flightlines", work / "meters", f"/output:{work / f'lines_t{threads}.gpkg'}", f"/threads:{threads}")
    for name in ("PulseDensity_10m.tif", "GroundReturns_2m.tif", "Flightlines_10m.tif", "qa_summary.csv"):
        check((work / "qa_t1" / name).read_bytes() == (work / "qa_t6" / name).read_bytes(), name)
    check((work / "int_t1.tif").read_bytes() == (work / "int_t6.tif").read_bytes(), "intensity image")

    def features(path, layer):
        with sqlite3.connect(path) as database:
            return database.execute(f"select source_id, n_points, gps_time_start, gps_time_end, centerline_length_m, hull_area_m2, geom from {layer}").fetchall()
    for layer in ("centerlines", "extents"):
        check(features(work / "lines_t1.gpkg", layer) == features(work / "lines_t6.gpkg", layer), "flightlines, " + layer)

    # 6. flightlines of known size: a line 3000 m long and 4 m wide, in meters and in feet,
    #    and another from a file without GPS time
    print("flightlines")
    random = numpy.random.default_rng(3)
    along = numpy.linspace(0, 3000, 300001)
    count = len(along)
    line = {"x": WEST + along, "y": SOUTH + random.uniform(0, 4, count), "z": numpy.full(count, 100.0), "intensity": numpy.ones(count, int),
            "return": numpy.ones(count, int), "class": numpy.ones(count, int), "source": numpy.full(count, 12), "time": 5000.0 + along / 60.0}
    untimed = {**line, "y": line["y"] + 500, "source": numpy.full(count, 3)}
    write_las(work / "lines" / "timed.las", line, UTM)
    write_las(work / "lines" / "untimed.las", untimed, UTM, has_time=False)
    write_las(work / "lines_feet" / "timed.las", to_state_plane(line), STATE_PLANE)
    write_las(work / "lines_feet" / "untimed.las", to_state_plane(untimed), STATE_PLANE, has_time=False)
    for folder in ("lines", "lines_feet"):
        run("flightlines", work / folder, f"/output:{work / f'{folder}.gpkg'}")
        center, extent = features(work / f"{folder}.gpkg", "centerlines"), features(work / f"{folder}.gpkg", "extents")
        check([row[0] for row in center] == [3, 12] and [row[0] for row in extent] == [3, 12], folder + ": one feature per source ID in both layers")
        check(center[0][6] is None and center[1][6] is not None and extent[0][6] is not None, folder + ": no center line without GPS time, but an extent")
        # the two systems scale the ground differently by a few parts in 10,000
        check(abs(center[1][4] - 3000) < 15, f"{folder}: length {center[1][4]:.2f} m of 3000")
        check(all(abs(row[5] - 12000) < 250 for row in extent), f"{folder}: areas {extent[0][5]:.1f} and {extent[1][5]:.1f} m2 of 12000")
        check(center[1][1] == count and center[1][2] == 5000.0 and abs(center[1][3] - 5050.0) < 1e-6, folder + ": return count and times")
    with rasterio.Env(), sqlite3.connect(work / "lines_feet.gpkg") as database:
        srs = database.execute("select srs_id from gpkg_geometry_columns where table_name = 'extents'").fetchone()[0]
        definition = database.execute("select definition from gpkg_spatial_ref_sys where srs_id = ?", (srs,)).fetchone()[0]
    check(CRS.from_wkt(definition) == CRS.from_string(STATE_PLANE), "the GeoPackage records the coordinate system")

    # 7. a damaged file is left out, named, and reported through the exit code
    print("damaged and missing input")
    write_las(work / "damaged" / "a.las", first, UTM)
    write_las(work / "damaged" / "b.las", second, UTM)
    whole = (work / "damaged" / "b.las").read_bytes()
    (work / "damaged" / "b.las").write_bytes(whole[:len(whole) // 2])
    write_las(work / "only_a" / "a.las", first, UTM)
    run("qareport", work / "only_a", "/outdir:" + str(work / "qa_only_a"))
    message = run("qareport", work / "damaged", "/outdir:" + str(work / "qa_damaged"), expect=2)
    check("b.las" in message, "the damaged file is named")
    whole_a = read(work / "qa_only_a" / "PulseDensity_10m.tif")[0]
    with_damage = read(work / "qa_damaged" / "PulseDensity_10m.tif")[0]
    check(numpy.array_equal(with_damage[:, :whole_a.shape[1]], whole_a) and with_damage[:, whole_a.shape[1]:].sum() == 0, "none of its points are used")
    run("flightlines", work / "damaged", "/output:" + str(work / "damaged.gpkg"), expect=2)
    run("intensityimage", work / "damaged", "/output:" + str(work / "damaged.tif"), expect=2)
    for name in ("qareport", "flightlines", "intensityimage"):
        run(name, work / "not_there.las", expect=1)
    run("qareport", work / "meters", "/cellsize:10km", expect=1)
    run("qareport", work / "meters", "/maxmem:0.000001", expect=1)

    # 8. degrees cannot give areas or lengths, but can be converted
    print("degrees")
    lon, lat = rasterio.warp.transform(UTM, "EPSG:4326", first["x"], first["y"])
    write_las(work / "degrees" / "a.las", {**first, "x": numpy.array(lon), "y": numpy.array(lat)}, "EPSG:4326")
    check("/outcrs" in run("qareport", work / "degrees", expect=1), "qareport advises /outcrs")
    check("/outcrs" in run("flightlines", work / "degrees", expect=1), "flightlines advises /outcrs")
    run("qareport", work / "degrees", "/outcrs:" + UTM, "/outdir:" + str(work / "qa_degrees"))
    check(numpy.array_equal(read_like(work / "qa_degrees" / "PulseDensity_10m.tif", work / "qa_only_a" / "PulseDensity_10m.tif", 0), whole_a), "converted from degrees, the density is the same")

    left = [path.name for path in work.rglob("*.partial.*")]
    check(not left, f"no unfinished files left behind {left}")
    print("All acquisition product tests passed." if failures == 0 else f"{failures} failure(s).")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
