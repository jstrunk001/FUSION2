"""End-to-end checks of topometrics, canopystats and gridsurfacestats.

Always checked, on small made-up rasters:
  - the terrain products of a plane, and how missing pixels are handled
  - a raster converted by the tool against the same raster converted
    beforehand with gdalwarp's own code (through rasterio), bilinear
  - a /reference raster in another coordinate system, the same way

Checked when the programs are given:
  --release <folder>   default output is the same as that release's output
                       (level ground now has no aspect; it used to be 270)
  --lazuli <exe>       every product against Lazuli's output on the same grid
  --dem <raster>       a further ground raster for the --release check; repeat it for more

Usage:
    python test_terrain_products.py <folder holding the built .exe files> <work folder> [options]
"""
import argparse
import subprocess
from pathlib import Path

import numpy as np
import rasterio
from rasterio.transform import from_origin
from rasterio.warp import Resampling, calculate_default_transform, reproject

NUM_PIXELS = 600
ORIGIN_X, ORIGIN_Y = 500010.0, 5000610.0
TPI_RADII = [40, 100, 200]


def run(exe, *arguments, expect_success=True):
    result = subprocess.run([str(exe), *[str(a) for a in arguments]], capture_output=True, text=True, timeout=120)
    assert (result.returncode == 0) == expect_success, f"{exe} {arguments}\n{result.stdout}\n{result.stderr}"
    return result.stdout + result.stderr


def write(path, values, crs="EPSG:26910", transform=None, nodata=np.nan):
    transform = transform or from_origin(ORIGIN_X, ORIGIN_Y, 1.0, 1.0)
    with rasterio.open(path, "w", driver="GTiff", height=values.shape[0], width=values.shape[1], count=1,
                       dtype="float32", crs=crs, transform=transform, nodata=nodata) as dst:
        dst.write(values.astype("float32"), 1)


def read_bands(path):
    """All bands by name, with missing pixels as NaN, and the transform"""
    with rasterio.open(path) as src:
        bands = {}
        for band_i in range(src.count):
            values = src.read(band_i + 1).astype("float64")
            if src.nodata is not None and not np.isnan(src.nodata):
                values[values == src.nodata] = np.nan
            values[~np.isfinite(values) | (values < -1e30)] = np.nan
            bands[src.descriptions[band_i] or str(band_i + 1)] = values
        return bands, src.transform


def largest_difference(first, second, is_angle=False):
    """Largest difference, after checking that the same pixels are missing"""
    num_mismatched = int((np.isnan(first) != np.isnan(second)).sum())
    difference = first - second
    if is_angle:
        difference = (difference + 180.0) % 360.0 - 180.0
    return float(np.nanmax(np.abs(difference))), num_mismatched


def make_surfaces(work):
    """A hilly ground model and a canopy height model, each with a missing block"""
    row, col = np.mgrid[0:NUM_PIXELS, 0:NUM_PIXELS].astype(float)
    dem = 900 + 0.25 * col - 0.15 * row + 25 * np.sin(col / 60) * np.cos(row / 45) + 6 * np.sin(col / 17 + row / 23)
    dem[300:360, 200:280] = np.nan
    rng = np.random.default_rng(7)
    chm = np.zeros((NUM_PIXELS, NUM_PIXELS))
    for center_col, center_row, height in zip(rng.uniform(0, NUM_PIXELS, 900), rng.uniform(0, NUM_PIXELS, 900), rng.uniform(8, 40, 900)):
        block = (slice(max(0, int(center_row) - 7), int(center_row) + 8), slice(max(0, int(center_col) - 7), int(center_col) + 8))
        distance = np.hypot(col[block] - center_col, row[block] - center_row)
        chm[block] = np.maximum(chm[block], np.where(distance < 6, height * (1 - distance / 12), 0))
    chm[100:140, 420:480] = np.nan
    write(work / "dem.tif", dem)
    write(work / "chm.tif", chm)
    write(work / "dsm.tif", dem + np.nan_to_num(chm))
    write(work / "flat.tif", np.full((NUM_PIXELS, NUM_PIXELS), 20.0))


def check_plane(exe_dir, work):
    # 1. a plane that drops 0.5 per unit toward the east
    row, col = np.mgrid[0:50, 0:60].astype(float)
    plane = 500.0 - 0.5 * col
    plane[20, 30] = np.nan
    write(work / "plane.tif", plane)
    run(exe_dir / "topometrics.exe", work / "plane.tif", "/metrics:all", "/tpiradius:5", "/angle:radians",
        f"/output:{work / 'plane_out.tif'}", f"/output-table:{work / 'plane_out.csv'}")
    bands, _ = read_bands(work / "plane_out.tif")
    assert list(bands) == ["mean_elevation", "slope_radians", "aspect_radians", "curvature", "profile_curvature", "plan_curvature",
                           "solar_radiation_index", "topo_ruggedness_index", "topo_position_index_5"], list(bands)
    assert np.allclose(bands["slope_radians"][10, 10], np.arctan(0.5))
    assert np.allclose(bands["aspect_radians"][10, 10], np.pi / 2)
    assert np.allclose(bands["curvature"][10, 10], 0, atol=1e-3)

    # 2. the missing pixel removes its 3 x 3 block and the outer edge is empty
    assert np.isnan(bands["slope_radians"][19:22, 29:32]).all()
    assert np.isfinite(bands["slope_radians"]).sum() == 48 * 58 - 9
    assert len((work / "plane_out.csv").read_text().splitlines()) == 50 * 60 + 1

    # 3. wrong option values stop the run
    for bad in ["/metrics:slop", "/angle:grads", "/tpiradius:-5", "/cellsize:0", "/cellsize:0.5", "/outcrs:EPSG:999999"]:
        run(exe_dir / "topometrics.exe", work / "plane.tif", bad, f"/output:{work / 'bad.tif'}", expect_success=False)
    write(work / "no_crs.tif", plane, crs=None)
    run(exe_dir / "topometrics.exe", work / "no_crs.tif", "/metrics:sri", f"/output:{work / 'bad.tif'}", expect_success=False)
    print("PASS  topometrics: plane, missing pixel, edge, table, and wrong options")


def warp_beforehand(source_path, out_path, out_crs, height_factor, grid=None):
    """Converts a raster with GDAL's warper, exact coordinates, bilinear"""
    with rasterio.open(source_path) as src:
        if grid is None:
            transform, width, height = calculate_default_transform(src.crs, out_crs, src.width, src.height, *src.bounds)
        else:
            transform, width, height = grid
        converted = np.full((height, width), np.nan, dtype="float32")
        reproject(src.read(1), converted, src_transform=src.transform, src_crs=src.crs, src_nodata=np.nan,
                  dst_transform=transform, dst_crs=out_crs, dst_nodata=np.nan, resampling=Resampling.bilinear, tolerance=0.0)
    write(out_path, converted.astype("float64") * height_factor, crs=out_crs, transform=transform)


def compare_runs(label, first_path, second_path, limits, max_mismatched):
    first, first_transform = read_bands(first_path)
    second, second_transform = read_bands(second_path)
    assert first_transform.almost_equals(second_transform, 1e-4), (first_transform, second_transform)
    for name in first:
        difference, num_mismatched = largest_difference(first[name], second[name], "aspect" in name)
        if "aspect" in name:
            # a direction means little on nearly level ground, where rounding
            # of the heights turns it, so it is compared on slopes above 2 degrees
            is_sloping = np.where(first["slope_degrees"] > 2.0, 1.0, np.nan)
            difference, _ = largest_difference(first[name] * is_sloping, second[name] * is_sloping, True)
        print(f"      {label} {name:24s} largest difference {difference:.3g}, pixels missing in one only {num_mismatched} of {first[name].size}")
        assert num_mismatched <= max_mismatched, (label, name, num_mismatched)
        assert difference <= limits.get(name, limits["default"]), (label, name, difference)


def check_conversion(exe_dir, work):
    # 1. each tool on the raster in meters with /outcrs, against the tool on
    #    the raster converted to Washington State Plane South feet beforehand
    feet = 3937.0 / 1200.0
    out_crs = "EPSG:2927"
    for name in ["dem", "chm"]:
        warp_beforehand(work / f"{name}.tif", work / f"{name}_feet.tif", out_crs, feet)
    # heights near 3,000 ft are stored to 0.00024 ft; two such steps across
    # 3.3 ft cells turn the aspect of a 2 degree slope by up to 0.25 degrees
    runs = [
        ("topometrics", "dem", ["/metrics:elevation,slope,aspect"], {"default": 0.01, "aspect_degrees": 0.25}),
        ("topometrics", "dem", ["/metrics:elevation,slope,aspect,sri,tri,tpi", "/cellsize:60", "/tpiradius:300"], {"default": 0.01}),
        ("canopystats", "chm", ["/cellsize:60"], {"default": 0.05}),
        ("gridsurfacestats", "chm", [], {"default": 0.05}),
    ]
    for run_i, (tool, name, options, limits) in enumerate(runs):
        inside, beforehand = work / f"convert_{run_i}_inside.tif", work / f"convert_{run_i}_before.tif"
        run(exe_dir / f"{tool}.exe", work / f"{name}.tif", f"/outcrs:{out_crs}", *options, f"/output:{inside}")
        run(exe_dir / f"{tool}.exe", work / f"{name}_feet.tif", *options, f"/output:{beforehand}")
        compare_runs(tool, inside, beforehand, limits, max_mismatched=10)

    # 2. a reference surface in the other system is sampled on the surface's grid
    shifted = work / "reference_feet.tif"
    with rasterio.open(work / "chm_feet.tif") as src:
        values, transform = src.read(1).astype("float64"), src.transform
    write(shifted, values + 10.0, crs=out_crs, transform=transform)
    message = run(exe_dir / "gridsurfacestats.exe", work / "chm.tif", f"/reference:{shifted}", f"/output:{work / 'volume_inside.tif'}")
    assert "resampled once" in message, message
    grid = (from_origin(ORIGIN_X, ORIGIN_Y, 1.0, 1.0), NUM_PIXELS, NUM_PIXELS)
    warp_beforehand(shifted, work / "reference_meters.tif", "EPSG:26910", 1.0 / feet, grid)
    run(exe_dir / "gridsurfacestats.exe", work / "chm.tif", f"/reference:{work / 'reference_meters.tif'}", f"/output:{work / 'volume_before.tif'}")
    compare_runs("gridsurfacestats /reference", work / "volume_inside.tif", work / "volume_before.tif", {"default": 0.05}, max_mismatched=10)

    # 3. /dtmcrs names the system of a reference that declares none
    write(work / "reference_none.tif", values + 10.0, crs=None, transform=transform)
    run(exe_dir / "gridsurfacestats.exe", work / "chm.tif", f"/reference:{work / 'reference_none.tif'}", f"/dtmcrs:{out_crs}", f"/output:{work / 'volume_named.tif'}")
    compare_runs("gridsurfacestats /dtmcrs", work / "volume_inside.tif", work / "volume_named.tif", {"default": 0.0}, max_mismatched=0)

    # 4. rasters of different sizes with nothing to convert are still refused
    write(work / "small.tif", np.ones((5, 5)))
    run(exe_dir / "gridsurfacestats.exe", work / "chm.tif", f"/reference:{work / 'small.tif'}", f"/output:{work / 'bad.tif'}", expect_success=False)
    print("PASS  converted by the tool and converted beforehand agree")


def check_release(exe_dir, release_dir, work, dems):
    # 1. default runs of both programs on every ground raster
    for dem_i, dem in enumerate([work / "dem.tif", work / "chm.tif", *dems]):
        for tool, options in [("topometrics", []), ("topometrics", ["/zmult:3.28", "/zshift:5"]), ("gridsurfacestats", []),
                              ("gridsurfacestats", [f"/reference:{dem}", "/zmult:2"])]:
            new, old = work / f"release_{dem_i}_new.tif", work / f"release_{dem_i}_old.tif"
            run(exe_dir / f"{tool}.exe", dem, *options, f"/output:{new}")
            run(release_dir / f"{tool}.exe", dem, *options, f"/output:{old}")
            with rasterio.open(new) as new_src, rasterio.open(old) as old_src:
                assert new_src.descriptions == old_src.descriptions and new_src.transform == old_src.transform
                assert new_src.crs == old_src.crs and new_src.nodata == old_src.nodata
                new_values, old_values = new_src.read(), old_src.read()
            num_level = 0
            if tool == "topometrics":
                # 2. level ground: 270 before, missing now
                is_level = (old_values[0] == 0) & (new_values[1] == -9999)
                num_level = int(is_level.sum())
                assert (old_values[1][is_level] == 270).all()
                old_values[1][is_level] = -9999
            num_different = int((new_values != old_values).sum())
            print(f"      {tool} {Path(dem).name} {len(options)} option(s): {new_values.size} values, {num_different} differ, {num_level} level cells without an aspect")
            assert num_different == 0, (tool, dem)
    print("PASS  default output equals the release's")


def lazuli_rumple(chm, cells):
    """Rumple with the constant Lazuli uses (0.5) in place of a quarter of the pixel area, for 1 m pixels"""
    result = np.full((NUM_PIXELS // cells, NUM_PIXELS // cells), np.nan)
    for row in range(result.shape[0]):
        for col in range(result.shape[1]):
            block = chm[row * cells:(row + 1) * cells, col * cells:(col + 1) * cells]
            if np.isnan(block).any():
                continue
            ul, ur, ll, lr = block[:-1, :-1], block[:-1, 1:], block[1:, :-1], block[1:, 1:]
            middle = (ul + ur + ll + lr) / 4
            ratios = [2 * np.sqrt(0.5 + (a - middle) ** 2 + (a - b) ** 2 / 2 - (a - b) * (a - middle))
                      for a, b in [(ll, ul), (ll, lr), (ul, ur), (ur, lr)]]
            result[row, col] = np.mean(ratios)
    return result


def check_lazuli(exe_dir, lazuli_exe, work):
    # 1. run Lazuli on the ground model (with the surface model as its points)
    #    and on two canopy models
    for name, surface, extra in [("topo", "dsm", [f"dem={(work / 'dem.tif').as_posix()}", "topo-scale=" + ",".join(map(str, TPI_RADII))]),
                                 ("canopy", "chm", ["skip-topo="]), ("flat", "flat", ["skip-topo="])]:
        out_dir = work / f"lazuli_{name}"
        out_dir.mkdir(exist_ok=True)
        settings = work / f"lazuli_{name}.ini"
        settings.write_text("\n".join([
            f"raster-input={(work / (surface + '.tif')).as_posix()}", f"output={out_dir.as_posix()}", "user-units=meters",
            "xres=10", "yres=10", "xorigin=0", "yorigin=0", "csm-cellsize=1", "minht=-1000", "maxht=5000", "smooth=1",
            "no-csm-fill=", "thread=6", "skip-point-metrics=", *extra]) + "\n")
        with open(work / f"lazuli_{name}.log", "w") as log:
            subprocess.run([str(lazuli_exe), "--nodefault", f"--ini-file={settings.as_posix()}"], stdout=log, stderr=log,
                           stdin=subprocess.DEVNULL, timeout=120, cwd=work)

    # 2. terrain products
    topo_dir = work / "lazuli_topo" / "Topography"
    run(exe_dir / "topometrics.exe", work / "dem.tif", "/metrics:all", "/tpiradius:" + ",".join(map(str, TPI_RADII)), "/cellsize:10",
        f"/output:{work / 'topo_all.tif'}")
    bands, transform = read_bands(work / "topo_all.tif")
    lazuli_names = ["MeanElevation_Meters", "Slope_Degrees", "Aspect_Degrees", "Curvature", "ProfileCurvature", "PlanCurvature",
                    "SolarRadiationIndex", "TopoRuggednessIndex_Meters"] + [f"TopoPositionIndex_{r}Meters_Meters" for r in TPI_RADII]
    for name, lazuli_name in zip(bands, lazuli_names, strict=True):
        lazuli_bands, lazuli_transform = read_bands(topo_dir / f"{lazuli_name}.tif")
        assert lazuli_transform == transform
        difference, num_mismatched = largest_difference(bands[name], lazuli_bands["1"], "aspect" in name)
        print(f"      Lazuli {lazuli_name:36s} largest difference {difference:.3g}, cells missing in one only {num_mismatched}")
        assert num_mismatched == 0 and difference < 1e-4, lazuli_name

    # 3. canopy summaries; Lazuli's rumple is checked against its own formula
    canopy_dir = work / "lazuli_canopy" / "CanopyMetrics"
    run(exe_dir / "canopystats.exe", work / "chm.tif", "/cellsize:10", f"/output:{work / 'canopy_stats.tif'}")
    bands, _ = read_bands(work / "canopy_stats.tif")
    for name, lazuli_name in [("csm_max", "MaxCSM_Meters"), ("csm_mean", "MeanCSM_Meters"), ("csm_stddev", "StdDevCSM_Meters")]:
        difference, num_mismatched = largest_difference(bands[name], read_bands(canopy_dir / f"{lazuli_name}.tif")[0]["1"])
        print(f"      Lazuli {lazuli_name:36s} largest difference {difference:.3g}, cells missing in one only {num_mismatched}")
        assert num_mismatched == 0 and difference < 1e-4, lazuli_name
    lazuli_values = read_bands(canopy_dir / "RumpleCSM.tif")[0]["1"]
    difference, num_mismatched = largest_difference(bands["csm_rumple"], lazuli_values)
    formula = lazuli_rumple(read_bands(work / "chm.tif")[0]["1"], 10)
    formula_difference = float(np.nanmax(np.abs(formula - lazuli_values)))
    print(f"      Lazuli RumpleCSM largest difference {difference:.3g}, cells missing in one only {num_mismatched}; "
          f"from the same formula with Lazuli's constant {formula_difference:.3g}")
    assert num_mismatched == 0 and formula_difference < 1e-4

    # 4. a level canopy has a surface area equal to its flat area
    run(exe_dir / "canopystats.exe", work / "flat.tif", "/cellsize:10", f"/output:{work / 'flat_stats.tif'}")
    level = read_bands(work / "flat_stats.tif")[0]["csm_rumple"]
    lazuli_level = read_bands(work / "lazuli_flat" / "CanopyMetrics" / "RumpleCSM.tif")[0]["1"]
    print(f"      rumple of a level canopy: canopystats {np.nanmean(level):.5f}, Lazuli {np.nanmean(lazuli_level):.5f}")
    assert np.allclose(level, 1.0)
    print("PASS  Lazuli's terrain and canopy products are matched (rumple differs as explained in the canopystats page)")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("exe_dir", type=Path)
    parser.add_argument("work", type=Path)
    parser.add_argument("--release", type=Path)
    parser.add_argument("--lazuli", type=Path)
    parser.add_argument("--dem", type=Path, action="append", default=[])
    arguments = parser.parse_args()
    work = arguments.work.resolve()
    work.mkdir(parents=True, exist_ok=True)
    make_surfaces(work)
    check_plane(arguments.exe_dir, work)
    check_conversion(arguments.exe_dir, work)
    for option, check in [("release", lambda: check_release(arguments.exe_dir, arguments.release, work, arguments.dem)),
                          ("lazuli", lambda: check_lazuli(arguments.exe_dir, arguments.lazuli, work))]:
        if getattr(arguments, option):
            check()
        else:
            print(f"SKIPPED  no --{option} given")
    print("ALL CHECKS PASSED")


if __name__ == "__main__":
    main()
