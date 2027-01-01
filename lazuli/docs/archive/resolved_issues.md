# Resolved issues: technical record

Root causes and fixes for problems found while running Lazuli on production data. Newest first.

---

## ISSUE-020 — Cells covered by a file with no usable points are left as NoData

**Status:** Resolved 2026-12-27.

**Cause.** Point metrics and band metrics count the files still to come for each cell and compute the cell when the count reaches zero. `LazuliController::lasThread` left a file early, without telling the handlers, when it could not be read, did not overlap the area of interest, or had no points that passed the filters. The count of every cell in that file's extent then never reached zero, so the cell was not computed even when other files had returns in it.

**Fix.** The controller calls `ProductHandler::skipLasFile` for such a file. The point-metric and band-metric handlers use it to lower their counts. Points read before a file failed are left out of the point metrics; band metrics add points as they are read, so they keep them.

**Check.** Two made-up tiles: A (400 cells) with ordinary heights, and B, covering A's right half, with every point above the maximum height. Version 1.0.20261226_235009 lost 200 of A's 400 cells when B was added. With the fix, every band of the height, cover, intensity, and strata rasters matches the run of A alone, for all returns and first returns. The same test with color and near-infrared values gave the same result for the 15 spectral rasters: 3,000 of 6,000 values lost before, none after, and no value different from the run of A alone.

---

## ISSUE-019 — `--raster-input` with `dem-algo=none` and cross-CRS `--out-crs` throws `CRS mismatch in cropRaster` after writing point metrics
**Date:** 2026-12-11 (found testing `Lazuli v0.9.20261211_124245` `--raster-input` on WA NAIP-CHM UTM 10N GeoTIFFs with `--out-crs=EPSG:5070`).
**Component:** [src/run/LazuliController.cpp:747-756](../src/run/LazuliController.cpp#L747-L756) `lasThread()` (`cropRaster(*uncroppedDem, projectedExtent, SnapType::near)`).
**Status:** **Resolved 2026-12-11 on `feature/static-single-exe` (`07677ac`, merged to `main`).** `AlreadyNormalizedApplier::getDem()` now projects its placeholder 1 x 1 DEM into the output CRS, so `cropRaster(*uncroppedDem, projectedExtent)` no longer throws a CRS mismatch when the input CRS differs from `--out-crs`. Regression test added in `RasterPointSourceTest`.

### Problem
In `--raster-input` mode with `dem-algo=none` and `--out-crs=EPSG:5070` (different from the input raster's UTM 10N CRS), all point metrics are computed and written cleanly by `handler->finishLasFile()` (line 742), matching FUSION2 `043` on 10,000/10,000 cells (`median |diff|`: `ht_mean` 0.034 m, `ht_p95` 0.030 m, `canopy_cover` 0.000%, median p95 37.51 m vs 37.51 m). Immediately afterward, line 747 gets a non-null `uncroppedDem` from `pointGetter->getDem()` (whose CRS does not match `projectedExtent`'s `EPSG:5070`), and line 750 throws `Fatal error: CRS do not match: CRS mismatch in cropRaster`, causing exit status 1 and aborting before `cleanUp()` / `Lazuli_Metadata_FINAL.pdf`.

### Fix
Return `nullptr` from `AlreadyNormalized::getDem()` (or skip lines 747–756 when `dem-algo=none` / no handler needs a DEM), or define `uncroppedDem`'s CRS as `outCrs`.

---

## ISSUE-018 — Crash (exit status 5) during Cat2D DEM reprojection on large WA NAIP-DAP LAZ files
**Date:** 2026-12-11 (found testing `Lazuli v0.9.20261211_114920` on the WA NAIP-DAP pilot block `x-0001990_y+0002830`).
**Component:** [src/algorithms/VendorRaster.hpp](../src/algorithms/VendorRaster.hpp) `_makeDem()` (`transformRaster` during `Cat2D` DEM reprojection across worker threads).
**Status:** **Resolved 2026-12-11 on `feature/raster-input` (`9355781`, merged to `main`).** `CoordTransform::transformSingleXY()` in [src/gis/src/CoordTransform.cpp](../src/gis/src/CoordTransform.cpp) now uses `PerThreadProj` (per-thread cloned `PJ*`, with a mutex around first-time `proj_clone`) instead of calling `proj_trans_generic` on the shared `PJ*` from `CoordTransformFactory`. Verified with 8-thread concurrent `transformRaster` test (`RasterPointSourceTest.transformRasterConcurrentAcrossThreads`, `EPSG:2927` -> `EPSG:5070`).

### Problem
When running 4 WA NAIP-DAP LAZ files (~8.2 GB / 1.1 B points each, `EPSG:2927`, US survey feet) against a cropped `EPSG:2927` 15-ft DTM (`dtm_local.tif`, 39.9 MB) with `--out-crs=EPSG:5070`, Lazuli crashed in 5.2 s (exit status 5) immediately after logging `Cat2D: DEM 0 CRS (EPSG:2927, US survey foot) differs from output CRS (EPSG:5070, metre); reprojecting.`

Windows Event Viewer (Application log, 12:13:35 PM) captured the crash:
- **Faulting module:** `proj_9.dll` (offset `0x0000000000049c27`)
- **Exception code:** `0xc0000005` (access violation during concurrent `Cat2D` DEM reprojection across worker threads).

### Workaround
Pre-warp the block DTM to `EPSG:5070` in meters before invoking Lazuli so `Cat2D` does not trigger. (Confirmed: this avoided the `proj_9.dll` crash on WA, though the subsequent 4-file / 4.4 B-point WA run did not complete — see follow-up investigation.)

---

## ISSUE-017 — Reprojecting a DEM (Cat2D) discards its vertical unit before Z-unit conversion; `vertScaleFactor()` reads post-transform CRS
**Date:** 2026-12-11 (found testing `Lazuli v0.9.20261211_114920` on CA and OR NAIP-DAP pilot blocks with `--out-crs=EPSG:5070 --user-units=m --vert-unit=meters`).
**Component:** [src/algorithms/VendorRaster.hpp:167-186](../src/algorithms/VendorRaster.hpp#L167-L186) `_makeDem()`; [src/parameters/LazuliParameters.cpp:324-327](../src/parameters/LazuliParameters.cpp#L324-L327) `vertScaleFactor()`.
**Status:** **Resolved 2026-12-11 on `feature/raster-input` (`9355781`, merged to `main`).** `VendorRasterApplier::_makeDem()` now preserves `origDemZUnits` across `transformRaster()` and converts DEM elevations once directly to `_targetZUnits` (from `VertUnitsParameter` when not in `CUSTOM` mode), and `LasFileParameter` captures native input Z units before reprojection to `outCrs` for `lasZUnits()` and `vertScaleFactor()`. Verified with `RasterPointSourceTest.vendorRasterCrossCrsPreservesDemZUnits` (`EPSG:3310` ft DEM -> `EPSG:5070` m output). A later fix, `71b0c06` (2026-12-14, `main`), covers 2D projected input CRSs such as `EPSG:2927`: the Z unit is inferred from the XY unit when unknown, Z is converted once into the target units, and the extra `_zScale` multiply applies only in custom mode. Regression test: `RasterPointSourceTest.vendorRasterWa2927UsFeetAgainst5070MeterDtm`.

### Problem
1. In `VendorRasterApplier::_makeDem()`, when a DEM's horizontal CRS differs from `outCrs` (e.g., CA `EPSG:3310` with `--dem-units=f`, or OR `EPSG:6557` with `--dem-units=f`, targeting `EPSG:5070` meters), line 167 calls `dem = transformRaster(dem.value(), projE.crs(), ExtractMethod::bilinear)`. That replaces `dem`'s CRS with `projE.crs()` (Z unit = meters) without converting DEM cell values from feet to meters. Line 183 (`!dem.crs().isConsistentZUnits(_dem->crs())`) then sees both as meters and skips `convertManyInPlace()`. DEM values stay in feet while LAS heights are in meters, so every point fails the height filter (`No points passed filters`).
2. In `LazuliParameters::vertScaleFactor()`, `lasExtents()[0].crs().getZUnits()` reads the already-reprojected extent CRS (`outCrs`), not the native LAS Z unit — so `_zScale` evaluates to `1.0` whenever `outCrs` is `EPSG:5070` (meters) and `vert-unit=meters`. Confirmed on a 1-file WA diagnostic (`Point_Cloud_1398590000_5100000.laz`, 1.1 B points, 2D `EPSG:2927` US survey feet, 1434 s, exit 0): PROJ leaves `p.z` in US survey feet (1,600–4,300 ft) for 2D `EPSG:2927`, while the pre-warped `EPSG:5070` meter DTM is in meters (490–1,320 m), so `p.z - dem` exceeds `maxht=200` and logs `No points passed filters`.

### Fix
Preserve `dem.value().crs().getZUnits()` across `transformRaster()` (or convert DEM Z units before `transformRaster()`), and capture native LAS Z units in `LasFileParameter` before reprojecting extents to `outCrs`.

### Workaround
- **CA (`EPSG:3310` meter LAZ, feet DTM):** Pre-convert the DTM to `EPSG:5070` in meters (`* 0.3048`), pass `--dem-crs=EPSG:5070 --dem-units=m --vert-unit=meters`. Verified on CA pilot: 249,885 cells matching FUSION2 (`median |diff|`: `ht_mean` 0.048 m, `ht_p95` 0.142 m, `canopy_cover` 0.000%).
- **OR (`EPSG:6557` compound feet LAZ, feet DTM):** Pre-convert the DTM to `EPSG:5070` in meters (`* 0.3048`), pass `--dem-crs=EPSG:5070 --dem-units=m --vert-unit=meters`. Verified on OR pilot: 247,644 cells matching FUSION2 (`median |diff|`: `ht_mean` 0.006 m, `ht_p95` 0.009 m, `canopy_cover` 0.016%).
- **WA (2D `EPSG:2927` USft LAZ, USft DTM):** Pre-warp the DTM to `EPSG:5070` keeping elevations in **US survey feet** (so both `p.z` and DTM stay in USft), and pass `--dem-crs=EPSG:5070 --dem-units=m --vert-unit=custom --vert-scale=0.304800609601219` so `VendorRaster.hpp:119,198` scales both `p.z` and DEM from USft to meters.

---

## ISSUE-016 — `LasFileParameter::prepareForRun()` skips elements and crashes (UB) when `--aoi-vector` erases a LAS file; cross-CRS AOI rejects overlapping files
**Date:** 2026-12-11 (found testing `Lazuli v0.9.20261211_114920` on CA, OR, and WA NAIP-DAP pilot blocks with an `EPSG:5070` AOI polygon).
**Component:** [src/parameters/LasFileParameter.cpp:87-99](../src/parameters/LasFileParameter.cpp#L87-L99) `LasFileParameter::prepareForRun()`; `overlapsAoI()` with cross-CRS inputs.
**Status:** **Resolved 2026-12-11 on `feature/raster-input` (`9355781`, merged to `main`).** Wrapped `++it` in `else { ++it; }` in `LasFileParameter::prepareForRun()`, and stored `_aoiVectorCrs` in `AoIParameter` so `overlapsAoI()` transforms vector AOI polygon envelopes into each input's CRS before testing overlap.

### Problem
1. In `LasFileParameter::prepareForRun()`:
   ```cpp
   if (!pm.overlapsAoI(las.ext)) {
       it = s.erase(it);
   }
   ++it;
   ```
   `++it` runs unconditionally after `s.erase(it)`. Whenever a file is erased, the next file is skipped; if the last element is erased (`it == s.end()`), `++it` increments past `end()` and crashes (observed exit code 884 on CA pilot; observed 6 of 12 files kept on OR and 2 of 4 on WA). `DemParameter.cpp:197-202` already uses the correct `else { ++it; }` pattern.
2. With `--aoi-vector` in `EPSG:5070` and inputs in `EPSG:6557` / `EPSG:2927` / `EPSG:3310`, `overlapsAoI()` returned false for overlapping LAS files and for the overlapping cropped DEM (`0 Dem Files Found`).

### Fix
Wrap `++it` in `else { ++it; }` in `LasFileParameter.cpp:95-99`, and verify `overlapsAoI()` transforms file/DEM extents into the AOI CRS (using `--las-crs`/`--dem-crs` overrides) before testing overlap.

---

## ISSUE-015 — Points exactly on a LAS file's right or bottom edge go to the wrong cell, or are lost, when that edge is also a cell edge
**Date:** 2026-12-10 (found comparing Lazuli with FUSION2 gridmetrics on the 36-tile region).
**Component:** [src/run/PointMetricHandler.cpp](../src/run/PointMetricHandler.cpp) `_ensureLocalBuffers()` builds each thread's cell grid from one file's extent; [src/gis/src/Alignment.hpp](../src/gis/src/Alignment.hpp) `colFromXUnsafe()` and `rowFromYUnsafe()` put `x == xmax` in the last column and `y == ymin` in the last row.
**Status:** **Resolved 2026-12-11 on `feature/fusion2-metrics`.** `metricCellExtent()` in [src/run/ProductHandler.hpp](../src/run/ProductHandler.hpp) widens a file's extent by 1/1000 of a cell on the right and bottom, adding the column or row just past a file edge that lies on a cell edge. The point metrics use it for the per-file grid, the count of files covering each cell, and finishing a file's cells; the spectral metrics use it for the count and for finishing. Verified: the 36-tile region comparison with FUSION2 now agrees in all 694 seam cells (one cell still differs, from a point at exactly 2.000 m); [r_scripts/check_spectral_metric_seams.qmd](../r_scripts/check_spectral_metric_seams.qmd) finds the spectral means of all 2,456 seam cells within 0.002 of the means computed from the points, where the build before the fix had 46 cells wrong by up to 25 units.

### Problem
Everywhere else Lazuli and FUSION2 assign a point on a cell edge to the same cell (the cell to the right, and the cell below). On a file's own right or bottom edge, the per-file grid keeps the point in the file's last column or row instead. When that file edge coincides with a 20 m cell edge, the point lands one cell to the left of, or above, the cell FUSION2 puts it in.

### Measurement
Lazuli `v0.9.20261210_193458_F2m` against FUSION2 0.0.6 (6b40f8a), 36-tile region, 20 m cells, all returns: 375,769 cells compared in 187 bands. The return counts differ in 694 cells, all in pairs across x = -92160 and y = 163840, the only file edges in the region that fall on a 20 m cell edge (the tiles are 2,048 m, so one file edge in five does). 199 points on x = -92160 and 211 on y = 163840 move one cell; no point is lost or counted twice. Every other cell agrees within 1e-4 in every band, except one cell where a single point's height above ground is 2.000 m, the canopy cutoff and a strata break, and the two programs round it to opposite sides.

The spectral metrics (`BandMetricHandler`) assign points on the shared grid, so a point on a file's right or bottom edge went to the right cell, but that cell was not counted for the file. When the neighboring file finished the cell first, the point arrived after the cell was written and was lost.

### Conditions that reproduce it
[r_scripts/compare_fusion2_region.qmd](../r_scripts/compare_fusion2_region.qmd); seam cells listed in `<local path>`.

---

## ISSUE-014 — Canopy relief ratio and skewness use different definitions from FUSION2
**Date:** 2026-12-09 (found comparing Lazuli All-Metrics output with FUSION2 gridmetrics on the runoff tile).
**Component:** [src/run/PointMetricCalculator.cpp](../src/run/PointMetricCalculator.cpp) — `canopyReliefRatio()`, `skewnessCanopy()`, `stdDevCanopy()`, `kurtosisCanopy()`.
**Status:** **Resolved 2026-12-10 on `feature/fusion2-metrics` (commit 1e451b4).** The point metrics now use FUSION2's formulas, ported line for line into [src/run/FusionPointStats.cpp](../src/run/FusionPointStats.cpp): relief ratio from the lowest canopy height, standard deviation, skewness, and kurtosis with FUSION2's n - 1 divisors, all from the heights themselves. [r_scripts/compare_fusion2_point_metrics.qmd](../r_scripts/compare_fusion2_point_metrics.qmd) compares every band with FUSION2 0.0.6 (commit 6b40f8a): largest difference 6e-8.

### Problem
- `canopyReliefRatio()` uses the canopy cutoff (2 m) as the minimum height; FUSION2 uses the lowest height in the cell. Median difference 0.003, but Lazuli is 0.035 higher on average and up to 0.48 higher in single cells.
- `skewnessCanopy()` divides by (n - 1) times the cubed population SD; FUSION2 divides by n. Up to 2.8 apart in single cells.
- SD, skewness, and kurtosis are computed from 1 cm bin midpoints rather than the heights themselves.

### Conditions that reproduce it
Same tile and DTM as ISSUE-012, `adv-point=1`, compared with FUSION2 run `runs_v2/tile_fusion2_grid_b2040_t16_r1` (one processing tile, so no seams).

---

## ISSUE-013 — Height histogram allocates a pointer table 100 times too large for every canopy cell
**Date:** 2026-12-09.
**Component:** [src/run/PointMetricCalculator.cpp](../src/run/PointMetricCalculator.cpp) `PointMetricCalculator::setInfo` and [src/run/PointMetricCalculator.hpp](../src/run/PointMetricCalculator.hpp) `SparseHistogram::incrementBin`.
**Status:** **Resolved 2026-12-10 on `feature/fusion2-metrics` (commit 1e451b4).** The histogram is removed. Each cell stores its canopy heights as floats (rounded to 2 cm steps, or 1/16 ft, unless `exact-heights` is set) and allocates nothing until its first point.

### Problem
`setInfo` computes the number of 1 cm bins, `ceil((max - canopy) / binsize)` = 9,800 for `maxht=100`, `canopy=2`, and passes it to `SparseHistogram::setNHists`. `SparseHistogram` uses that number as the count of 100-bin blocks, so `incrementBin` resizes `_data` to 9,800 pointers (78 KB) for every cell that receives a canopy point; 98 pointers would cover the range.

### Measurement
Grid-metric run on the runoff tile at 16 threads: peak memory 1.22 GB with `maxht=100` and 0.93 GB with `maxht=60` (9,800 against 5,800 pointers per cell). About 0.75 GB of the 1.22 GB peak is this table; the topography-only run peaks at 0.3 GB.

---

## ISSUE-012 — Height percentiles off by up to 1.1 m where the target falls next to empty 1 cm bins
**Date:** 2026-12-09.
**Component:** [src/run/PointMetricCalculator.cpp](../src/run/PointMetricCalculator.cpp) `_quantileCanopy()`, lines 252-258.
**Status:** **Resolved 2026-12-10 on `feature/fusion2-metrics` (commit 1e451b4).** Percentiles are now type-7 percentiles of the stored heights, as in FUSION2, so no interpolation across empty bins remains. The comparison script finds every percentile band equal to FUSION2's within 6e-8 m on the runoff tile.

### Problem
Lazuli percentiles agree with FUSION2 to a median of 2-3 mm, with 99% of cells within 2.5-11 cm, but some cells differ by 0.3-1.1 m. Exact type-7 percentiles computed in R from the clipped, normalized points of the two worst cells agree with FUSION2, not with Lazuli:

| Cell center | Metric | R (exact) | FUSION2 | Lazuli |
|---|---|---|---|---|
| -89010, 167270 (1,326 canopy points) | P10 | 22.164 | 22.164 | 21.036 |
| -89110, 166910 (1,393 canopy points) | P99 | 52.09 | 52.12 | 53.04 |

Likely cause, from reading the code: after the loop overshoots the target, `needed` counts points back from the end of the bin, but `_estimatePointValue(binIdx, needed)` counts from the start of the bin. When `needed` is 1 or less, `previousvalue` still holds a point from an earlier, possibly distant bin, so the interpolation blends across an empty gap.

### Conditions that reproduce it
Lazuli `v0.9.20261001_114037`, the runoff tile and DTM below, `xres=20`, `canopy=2`, `maxht=100`, `adv-point=1`, 16 threads. Comparison script and clipped cells: session scratch files, not kept.

---

## ISSUE-011 — Grid runs on a single 17-million-point tile take ~20 s at any thread count: the point pass runs on one thread
**Date:** 2026-10-01 (discovered during the FUSION2 vs Lazuli runoff, `FusionTests` project). Cause measured 2026-12-09.
**Component:** [src/run/LazuliController.cpp](../src/run/LazuliController.cpp) — `processFullArea()` gives each worker thread a whole LAS file (lines 139-150), and `lasThread()` reads every point of a file even when no enabled product uses points (lines 686-704).
**Status:** **Open — cause known; fix planned in [fusion2_parity_plan_20261209.md](fusion2_parity_plan_20261209.md), phase 5.**

### Problem
On the single 17-million-point tile, grid metrics only, canopy and trees only, and topography only each took 20-23 s at 1, 4, 16, 48, and 96 threads. FUSION2 grid metrics took 14-17 s at 16 or more threads.

### Cause (measured 2026-12-09)
Console progress lines were time-stamped as they were printed:

| Run | Setup | Reading points (one thread) | Tiles | Finalizing and writing | Total |
|---|---|---|---|---|---|
| Grid metrics | 3.7 s | 18.2 s | 0.1 s | 3.7 s | 26 s |
| Topography only | 2.2 s | 14.7 s | 0.2 s | 1.6 s | 19 s |

- The unit of work in the point pass is one LAS file, so a single file uses one thread whatever the thread setting.
- The topography-only run reads, decompresses, and height-normalizes all 17 million points although topography uses none of them.
- Setup and wrap-up (CRS checks, metadata PDFs, diagnostics GeoPackage) take about 2-4 s.
- At one thread Lazuli (about 20 s) and FUSION2 single-file mode (18 s) read the tile at about the same speed.

### Conditions that reproduce it
- Lazuli `v0.9.20261001_114037` (main, code identical to `5bacb11`), CLI run with `--ini-file`, 16 threads.
- Input: one NAIP3D LAZ tile, `2024_hxip_california_albers_point_cloud_-88064_167936.laz` (LAS 1.4, point format 8, 17,069,920 points, EPSG:3310 + NAVD88 height in metres), staged at `<local path>`; DTM `<local path>` (EPSG:3310, metres).

### Fix
Skip the point pass when no enabled product uses points; split large files into block ranges so several threads can read one file. See plan phase 5.

### Effect on the runoff
Counts toward Lazuli's time, as it would in normal use. It matters most for runs with fewer files than threads.

---

## ISSUE-010 — Wrong "earlier than version 1.4" warning for LAS 1.4 files
**Date:** 2026-10-01 (discovered during the FUSION2 vs Lazuli runoff, `FusionTests` project).
**Component:** [src/parameters/LasFileParameter.cpp:239-245](../src/parameters/LasFileParameter.cpp#L239-L245) — `LasFileParameter::getLas`, the `out.versionMinor() < 4` test; the message is also counted in [src/run/LazuliController.cpp:593](../src/run/LazuliController.cpp#L593).
**Status:** **Fixed** on `fix/compound-crs` (2026-12-09); unit test passes; the warning no longer appears on the NAIP3D tile.

### Cause and fix
`LasReader` never set the minor version: `LasExtent`'s own constructors set `_versionMinor`, but the `LasReader` constructor in [src/gis/src/CurrentLasPoint.cpp](../src/gis/src/CurrentLasPoint.cpp) did not, so every file read through it reported version 1.0. The constructor now copies `VersionMinor` from the header. Test `LasReaderTest.versionMinor` checks that `LasReader` and `LasExtent` agree on a LAS 1.4 and a LAS 1.0 file.

### Problem (verbatim, from `FusionTests/docs/tool_issues_log.md`, entry L2)
> Lazuli logs "Some or all of the laz files are earlier than version 1.4" for files whose headers say LAS 1.4, point format 8.

### Conditions that reproduce it
- Same run setup as ISSUE-011: the NAIP3D tile above, LAS 1.4, point format 8, with no CRS set by hand (the warning only fires when `_crs.cachedCrs()` is empty).
- Every run on this tile logs the warning once.

### Lead (not yet confirmed)
The warning has a single trigger, `out.versionMinor() < 4`. For a file whose header says 1.4, that points at `LasReader::versionMinor()` returning the wrong value for these LAZ files (for example, the minor version not read from the compressed header). Check `versionMinor()` on this file directly.

### Effect on the runoff
None on results. The warning tells users to set the CRS by hand when the files' CRS is fine.

---

## ISSUE-009 — Compound LAS CRS read as "3310+Unknown", which triggers a needless DEM reprojection
**Date:** 2026-10-01 (discovered during the FUSION2 vs Lazuli runoff, `FusionTests` project).
**Component:** [src/algorithms/VendorRaster.hpp:144-167](../src/algorithms/VendorRaster.hpp#L144-L167) — the `isConsistentHoriz()` check that decides to call `transformRaster()` on the DEM; vertical-CRS parsing of WKT `COMPD_CS` in the LAS CRS reader; the area-of-use warning in [src/utils/CrsValidator.cpp:406](../src/utils/CrsValidator.cpp#L406).
**Status:** **Fixed** on `fix/compound-crs` (2026-12-09); GIS unit tests pass (104 of 104); verified on the NAIP3D tile.

### Cause and fix
The horizontal parts were not identical. The file's WKT writes the GRS 1980 inverse flattening as 298.257222096 (EPSG: 298.257222101) and the central meridian as -119.99999999999999 (EPSG: -120). PROJ's strict equivalence test rejects both, so `isConsistentHoriz()` returned false and the DEM was reprojected. The vertical part is `VERT_DATUM["navd88_geo12a_conus.bin"]`, a geoid file name rather than a datum PROJ can identify, so "Unknown" in the log is a label only; it played no part in the decision.

Changes in [src/gis/src/CoordRef.cpp](../src/gis/src/CoordRef.cpp):
1. When the strict test fails, `isConsistentHoriz()` now moves a 5 x 5 grid of points across the CRS's area of use from one CRS to the other and accepts the pair when no point moves more than 1 mm (projected) or 1e-8 degrees (geographic).
2. The numeric test refuses a pair whose datums carry different authority codes (NAD83 and NAD83(2011), for example), and a pair PROJ can join only by a "ballpark" step. Without shift grids installed, such pairs move no points, yet they are different CRSs.
3. Neither the LAS CRS nor the DTM CRS (rebuilt by GDAL from GeoTIFF keys) carries an area of use, which the numeric test needs to place its sample points. `areaOfUseOrLookup()` now takes it from the database entry of the CRS's authority code, or from the database CRS that PROJ identifies as the best match (at least 70% confidence).
4. An area of use that crosses the 180th meridian (west > east: Fiji, New Zealand, NAD83 and NAD27 because of the Aleutians) is unwrapped before sampling.
5. The result cache now holds references to both CRS objects. It was keyed by bare object addresses, which can be reused after an object is freed, and returned stale results when tests ran together.

Tile check (2026-12-09, `Lazuli_crs.exe` build 0.9.20261209_165607_Crs, 16 threads, run.ini of `runs_v2/tile_lazuli_grid_b0000_t16_r1`): no "reprojecting" line and no version warning in the console log; run time 21.5 s, against 22.8 s with the reprojection; all 44 output rasters identical to the earlier run (same grid, same missing cells, no value changed), because resampling between two equal CRSs on the same grid returns the same DEM values. A verbose-only note, "proj_get_area_of_use returned no result for CRS: 3310+Unknown", still comes from the separate check in `src/utils/CrsValidator.cpp`.

CRS sweep (`src/gis/src/test/coordrefsweeptest.cpp`; full run `LazuliGis_test.exe --gtest_also_run_disabled_tests --gtest_filter=CoordRefSweep.*`, about 10 minutes; every 100th CRS runs in the normal suite). Over all 5,974 non-deprecated EPSG projected and geographic 2D CRSs:

| Pair kind | Pairs | Wrong, old strict test | Wrong, new test |
|---|---|---|---|
| Same CRS re-read from ESRI WKT | 5,964 | 2,022 | 35 |
| Same CRS re-read from GDAL WKT | 5,925 | 1,396 | 30 |
| Same, inverse flattening lowered by 5e-9 (NAIP3D rounding) | 5,925 | 1,396 | 30 |
| Same projection, different datum code (database copies) | 6,440 | 6 | 6 |
| Same, one side re-read from ESRI WKT | 6,439 | 7 | 7 |
| Same CRS in US survey feet | 4,398 | 0 | 0 |
| Next EPSG code | 5,973 | 8 | 0 |

No pair that must differ is accepted by the new test unless PROJ's strict test also accepts it. The 13 such pairs are ETRS89 against national realizations of it (EUREF-FIN, ETRS89-NOR), which PROJ treats as one datum. The remaining misses on matching copies are Krovak, Ferro and Lisbon prime meridians, old Greenland and Faroe datums, the multi-zone "UTM grid system" codes 32600 and 32700, and Norway's north-east-axis UTM codes in ESRI form; for these Lazuli reprojects, as before. A CRS re-read from a PROJ string is rejected in 4,894 of 5,951 cases by both tests, because a PROJ string carries no datum identity. Mean time of one uncached comparison: 1.5 ms (GDAL WKT) to 34 ms (PROJ string); results are cached.

Tests in `coordreftest.cpp`: `naip3dTileMatchesRunoffDtm` reads the real tile and `dtm_m.tif` and checks they match horizontally, before and after the output-unit step (skipped when the runoff files are absent); the NAIP3D compound WKT matches EPSG:3310 horizontally both ways; it does not match EPSG:26910, EPSG:6414 (NAD83(2011) California Albers), or EPSG:3310 altered to US feet; the cache gives correct results over 50 rounds of creating and freeing CRS objects.

### Problem (verbatim, from `FusionTests/docs/tool_issues_log.md`, entry L1)
> The NAIP3D files carry a WKT compound CRS (NAD83 / California Albers + NAVD88 height in meters). Lazuli reports the LAS CRS as "Projected" and the output CRS as `EPSG:3310+Unknown`, then logs "Cat2D: DEM 0 CRS (EPSG:3310, metre) differs from output CRS (EPSG:3310+Unknown, metres); reprojecting." The DEM is in the same horizontal CRS and the same vertical unit, so no reprojection is needed. Also logged: "proj_get_area_of_use returned no result for CRS: 3310+Unknown".

### Conditions that reproduce it
- Same run setup as ISSUE-011: the NAIP3D tile (WKT compound CRS, EPSG:3310 + NAVD88 metres) with the DTM `dtm_m.tif` (EPSG:3310, metres).
- Every run logs the reprojection warning for DEM 0 and the area-of-use warning.

### Lead (not yet confirmed)
The reprojection is triggered by `!dem.crs().isConsistentHoriz(projE.crs())` in `VendorRaster.hpp`. The horizontal parts here are both EPSG:3310, so `isConsistentHoriz()` returns false for a compound CRS whose vertical part is Unknown even when the horizontal part matches. Two fixes are needed:
1. Resolve the vertical part of a WKT `COMPD_CS` (here NAVD88, metres) instead of leaving it Unknown.
2. Have `isConsistentHoriz()` compare the horizontal part only, so a matching horizontal CRS skips the DEM reprojection whatever the vertical part says.

### Effect on the runoff
Adds time to every Lazuli run (part of ISSUE-011). The bilinear reprojection resamples the DEM, so Lazuli heights can differ slightly from FUSION2's for reasons outside the metric code; the runoff's comparison script checks Lazuli's normalized heights against the shared DTM.

---

