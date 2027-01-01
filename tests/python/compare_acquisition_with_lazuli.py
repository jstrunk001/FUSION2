"""Compare qareport, flightlines, and intensityimage with Lazuli on one file.

Usage: python compare_acquisition_with_lazuli.py <folder of FUSION2 programs> <Lazuli.exe> <point cloud> <work folder> [ground raster]

Runs both programs on the same file with the same filters, lines the rasters
up by their map position (Lazuli's cover whole 30 m metric cells, so they can
be larger, and are in meters even when the points are in feet), and prints the largest difference of each. Nothing is deleted:
give a new work folder for each run. This is a measuring script, not a pass or
fail test, because it needs a Lazuli release.
"""
import csv
import math
import sqlite3
import subprocess
import sys
from pathlib import Path

import numpy
import rasterio


def run(command, log_path):
    with open(log_path, "w") as log:
        result = subprocess.run([str(part) for part in command], stdout=log, stderr=subprocess.STDOUT, timeout=600)
    if result.returncode != 0:
        print(Path(log_path).read_text()[-2000:])
        raise SystemExit(f"{command[0]} ended with exit code {result.returncode}")


def meters_per_unit(raster):
    # FUSION2 writes no coordinate system when the file declares one only in an extended record
    return raster.crs.linear_units_factor[1] if raster.crs else 1.0


def compare_rasters(label, fusion_path, lazuli_path):
    with rasterio.open(fusion_path) as fusion, rasterio.open(lazuli_path) as lazuli:
        a = fusion.read(1, masked=True).astype(float).filled(numpy.nan)
        b = lazuli.read(1, masked=True).astype(float).filled(numpy.nan)
        unit_a, unit_b = meters_per_unit(fusion), meters_per_unit(lazuli)
        cell = fusion.res[0] * unit_a
        col = (fusion.bounds.left * unit_a - lazuli.bounds.left * unit_b) / cell
        row = (lazuli.bounds.top * unit_b - fusion.bounds.top * unit_a) / cell
        offset = max(abs(col - round(col)), abs(row - round(row)))
        size_gap = abs(cell - lazuli.res[0] * unit_b)
        # Lazuli stores mean intensity as a whole number with the fraction dropped
        if numpy.issubdtype(lazuli.dtypes[0], numpy.integer):
            a = numpy.floor(a)
            label += " (fraction dropped)"
    # 1. put both on one grid that covers the two of them
    col, row = round(col), round(row)
    top, left = max(0, -row), max(0, -col)
    rows = max(top + b.shape[0], top + row + a.shape[0])
    cols = max(left + b.shape[1], left + col + a.shape[1])
    grid_a = numpy.full((rows, cols), numpy.nan)
    grid_b = numpy.full((rows, cols), numpy.nan)
    grid_a[top + row:top + row + a.shape[0], left + col:left + col + a.shape[1]] = a
    grid_b[top:top + b.shape[0], left:left + b.shape[1]] = b
    # 2. differences, and cells with a value in only one of them (0 counts as no value here:
    #    Lazuli fills the whole of its larger grid with zeros)
    both = ~numpy.isnan(grid_a) & ~numpy.isnan(grid_b)
    only_one = (numpy.nan_to_num(grid_a) != 0) & numpy.isnan(grid_b) | (numpy.nan_to_num(grid_b) != 0) & numpy.isnan(grid_a)
    gap = numpy.abs(grid_a[both] - grid_b[both])
    print(f"{label}: {both.sum()} cells compared, largest difference {gap.max():.6g}, cells that differ {(gap > 1e-4).sum()}, "
          f"cells with a value in only one {only_one.sum()}, largest value {numpy.nanmax(grid_a):.6g}, "
          f"grid offset {offset:.2g} cells, cell size difference {size_gap:.2g} m")


def read_lines(path, layer):
    with sqlite3.connect(path) as database:
        return {row[0]: row[1:] for row in database.execute(
            f"select source_id, n_points, gps_time_start, gps_time_end, centerline_length_m, hull_area_m2 from {layer}")}


def main():
    programs, lazuli, cloud, work = (Path(text).resolve() for text in sys.argv[1:5])
    ground = sys.argv[5] if len(sys.argv) > 5 else None
    work.mkdir(parents=True, exist_ok=False)

    # 1. Lazuli, with no height filter that FUSION2 lacks, and one thread because its
    #    flightline sampling depends on the order points arrive in
    flat = ["--qa-report", "--qa-ground-returns", "--flightline-vector"]
    common = ["--nodefault", "--las", cloud, "--minht", "-1000000", "--maxht", "1000000", "--class", "~7,18", "--thread", "1"]
    run([lazuli, *common, "--output", work / "lazuli", "--dem-algo", "none", *flat, "--fine-int", "--fine-int-no-cutoff"], work / "lazuli.txt")

    # 2. FUSION2
    run([programs / "qareport.exe", cloud, f"/outdir:{work / 'qa'}"], work / "qareport.txt")
    run([programs / "flightlines.exe", cloud, f"/output:{work / 'flightlines.gpkg'}"], work / "flightlines.txt")

    # 3. rasters
    qa = next((work / "lazuli").rglob("qa_summary.csv")).parent
    for stem in ("PulseDensity_*.tif", "GroundReturns_*.tif", "Flightlines_*.tif"):
        compare_rasters(stem, next((work / "qa").glob(stem)), next(qa.glob(stem)))
    intensity = [path for path in (work / "lazuli").rglob("*MeanIntensity*.tif")]
    print("Lazuli intensity files:", [str(path.relative_to(work)) for path in intensity])
    run([programs / "intensityimage.exe", cloud, f"/output:{work / 'intensity.tif'}", "/cellsize:1m"], work / "intensity.txt")
    compare_rasters("MeanIntensity", work / "intensity.tif", intensity[0])

    # 4. the same image above a height cutoff, when a ground raster is given
    if ground:
        with rasterio.open(work / "intensity.tif") as image:
            cutoff = 2.0 / meters_per_unit(image)   # FUSION2 takes heights in the units of the points
        run([lazuli, *common, "--output", work / "lazuli_cut", "--dem", ground, "--fine-int", "--canopy", "2"], work / "lazuli_cut.txt")
        cut = next((work / "lazuli_cut").rglob("*MeanCanopyIntensity*.tif"))
        run([programs / "intensityimage.exe", cloud, f"/output:{work / 'intensity_cut.tif'}", "/cellsize:1m",
             f"/ground:{ground}", f"/minht:{cutoff}"], work / "intensity_cut.txt")
        compare_rasters("MeanCanopyIntensity", work / "intensity_cut.tif", cut)

    # 5. summary table side by side
    with open(work / "qa" / "qa_summary.csv", newline="") as ours, open(qa / "qa_summary.csv", newline="") as theirs:
        for a, b in zip(csv.DictReader(ours), csv.DictReader(theirs)):
            print(f"  {a['metric']:32s} FUSION2 {a['value']:>12s} of {a['total_cells']:>8s}   Lazuli {b['value']:>12s} of {b['total_cells']:>8s}"
                  + ("" if (a["metric"], a["value"], a["total_cells"]) == (b["metric"], b["value"], b["total_cells"]) else "   DIFFERENT"))

    # 6. flightlines
    other = next((work / "lazuli").rglob("flightlines.gpkg"))
    for layer in ("centerlines", "extents"):
        ours, theirs = read_lines(work / "flightlines.gpkg", layer), read_lines(other, layer)
        print(f"{layer}: source IDs the same: {sorted(ours) == sorted(theirs)}")
        for source in sorted(set(ours) & set(theirs)):
            a, b = ours[source], theirs[source]
            same_time = all(x == y or math.isclose(x or 0, y or 0) for x, y in zip(a[1:3], b[1:3]))
            print(f"  {source}: returns {a[0]} / {b[0]}, times same {same_time}, length {a[3]:.3f} / {b[3]:.3f} m, area {a[4]:.3f} / {b[4]:.3f} m2")


if __name__ == "__main__":
    main()
