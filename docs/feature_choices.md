# U14 Shared-Feature Evaluation and Choices

Date: 2027-01-02. Branch evaluated: `feature/unified-lazuli` (commit `e492ae0`, containing `1385e42`).

This report compares every feature implemented in both FUSION2 and Lazuli, using measurements on the 36-file NAIP3D benchmark region, the single 17.1-million-point NAIP3D tile, a real multi-return lidar tile, and prior verification suites. It recommends one implementation for each feature before any duplicate code is removed. No code has been removed yet; this document is ready for review and sign-off.

## 1. Test System, Datasets, and Builds

- **Hardware and OS:** Intel Xeon Gold 6252 (24 physical cores, 48 logical threads), 255.6 GB RAM (223.9 GB free at start), Windows 11 Pro for Workstations (build 10.0.26300).
- **Primary benchmark datasets (`K:/c_archive/fusion_lapis_runoff/input`):**
  - `laz_region`: 36 NAIP3D California Albers LAZ files, 6.181 GB total (all points have return number 0).
  - `laz_tile`: 1 NAIP3D LAZ file (`2024_hxip_california_albers_point_cloud_-88064_167936.laz`), 184.2 MB, 17.1 million points.
  - `dtm/dtm_m.tif`: 19.5 MB ground elevation model in meters.
- **Multi-return lidar dataset:** `lazuli/src/test/testdata/real_data.laz` (4.5 MB, 539,749 points, returns 1 to 7) with `real_data_left.tif` (covers columns 0 to 9 of the 20-column grid).
- **Extra flightline dataset:** `FUSION2-examples/data/raw/lidar_full_tiles/TC_1372.laz` (32.3 MB, real multi-return lidar with GPS times and return-1 points).
- **Built programs (`C:/Users/Jacob/AppData/Local/national_scale/build/FUSION2_unified/bin`):**
  - FUSION2 tools built with MinGW/Rtools from `1385e42` (static GDAL with GeoPackage, static LASzip).
  - Lazuli built with Visual Studio 2022 (`Lazuli v1.0.20270102_001534`, static vcpkg libraries, lazperf).
- **Measurement method:** `tests/python/u14_benchmark.py` runs each command inside a Windows Job Object to record exact process-tree elapsed time, peak memory (`PeakJobMemoryUsed`), total CPU time (`TotalUserTime + TotalKernelTime`), and average busy cores. Each timing configuration ran 1 warmup pass followed by 3 measured repeats at 24 threads on an idle machine.

## 2. Numerical Agreement First

Per `unified_plan.md` Section 8, differences in outputs are checked and explained before speed or memory is considered.

| Comparison | Dataset and grid | Bands matched | Cells compared | One-sided NoData | Median abs. diff. | Max abs. diff. | Explanation |
|---|---|---:|---:|---:|---:|---:|---|
| B1: Single NAIP3D tile | `laz_tile`, 20 m cells, 2 m cutoff, 6 strata | 187 / 187 | 1,952,056 | 0 | 0.0 | 6.0e-08 (`stratum_01_min`) | Single-precision float rounding only |
| B2: 36-file NAIP3D region | `laz_region`, 20 m cells, 2 m cutoff, 6 strata | 187 / 187 | 69,593,400 | 0 | 0.0 | 1.0 (`stratum_01_count`) | Exactly 1 cell of 378,225 has a point at exactly 2.000 m, flipping between `stratum_01` and `stratum_02` (54 bands affected by that 1 cell; `ht_variance` max diff 0.425, `canopy_cover` max diff 0.071) |
| B4: Multi-return lidar (interior) | `real_data.laz` returns 1–7, 5 m cells, cols 0–9 | 187 / 187 | 33,660+ | 0 | 0.0 | 0.0 | Bit-exact inside `real_data_left.tif` |
| B4: Multi-return lidar (edge col 10) | `real_data.laz`, col 10 straddling DTM right edge | 187 / 187 | 20 edge cells | 0 | 0.0 | differs | Bilinear interpolation rule differs at the exact raster edge of `real_data_left.tif` |

Summary of previously verified product checks on the unified build (`test_terrain_products.py`, `test_acquisition_products.py`, `test_tile_grid_alignment.py`):

- **Terrain and canopy summaries (`topometrics`, `canopystats`, `gridsurfacestats`):** matched Lazuli within single-precision rounding on all 14 products (elevation max diff 6.0e-05, slope 7.6e-06, aspect 3.1e-05, curvatures <= 7.2e-07, SRI 2.4e-07, TRI 1.9e-06, TPI 0.0, CSM max 0.0, CSM mean 1.1e-05, CSM stddev 1.3e-05). `canopystats` reports rumple 1.00000 on a level canopy; Lazuli's older release reports 1.41421 (fixed in `lazuli/` on this branch).
- **Acquisition products (`qareport`, `flightlines`, `intensityimage`):** match Lazuli except for small cell-edge point assignment differences and the new GeoPackage writer.
- **Tile grid alignment:** all 5 point-to-raster tools align to `0.00e+00` grid offset in `pipeline` with exact cell-multiple tiles, and `pipeline` refuses tile/extent/buffer combinations that would leave incomplete edge cells (`1385e42`).

## 3. Speed, Memory, and I/O Measurements

### B1 — Single large file (`laz_tile`, 17.1M points, 20 m cells, 187 bands, 24 threads)

3 measured repeats after 1 warmup pass:

| Program | Elapsed median (range), s | Peak memory median (max), GB | CPU median, s | Busy cores median |
|---|---:|---:|---:|---:|
| FUSION2 `gridmetrics` | 16.27 (16.05–16.56) | 0.54 (0.54) | 16.20 | 1.00 |
| Lazuli point metrics | 20.51 (20.47–20.68) | 0.99 (0.99) | 20.42 | 0.99 |

Neither program uses multiple threads on a single plain LAZ file today. FUSION2 finishes 21% faster and uses 45% less memory.

### B2 — 36-file region (`laz_region`, 6.181 GB, 20 m cells, 187 bands, 24 threads)

3 measured repeats after 1 warmup pass:

| Program and mode | Elapsed median (range), s | Peak memory median (max), GB | CPU median, s | Busy cores median |
|---|---:|---:|---:|---:|
| FUSION2 `gridmetrics` file-parallel (default) | 44.76 (43.50–46.86) | 8.18 (8.35) | 773.3 | 16.81 |
| Lazuli point metrics | 63.15 (62.73–73.25) | 13.17 (13.30) | 677.9 | 10.65 |
| FUSION2 `gridmetrics` tiled (2040 m tiles, 50 m buffer, `/merge`) | 262.18 (253.97–274.77) | 5.02 (5.02) | 1,282.6 | 4.89 |

Key finding: FUSION2's file-parallel mode is now **29% faster** than Lazuli (`44.76 s` vs. `63.15 s`) and uses **38% less peak memory** (`8.18 GB` vs. `13.17 GB`), while keeping 16.8 cores busy vs. Lazuli's 10.7. Lazuli uses 12% less total CPU (`677.9 s` vs. `773.3 s`), largely because it writes 8 smaller compressed rasters and handles batches efficiently, but its memory footprint is 5.0 GB higher. FUSION2's tiled mode remains the lowest-memory option (5.02 GB) when a grid exceeds `/maxmem`, though it is 5.9x slower because its blocks run sequentially and decompress edge files multiple times.

### B3 — Multiple products together (`laz_tile`, 17.1M points, 24 threads)

Single run of each program:

| Run | Exit | Elapsed, s | Peak memory, GB | CPU, s | Notes |
|---|---:|---:|---:|---:|---|
| Lazuli all-in-one (point metrics, CSM 1 m, canopy stats, topo, fine intensity, QA) | 0 | 27.07 | 1.12 | 28.86 | Reads the 184.2 MB LAZ file once |
| FUSION2 `gridmetrics` (187 bands, 20 m) | 0 | 16.14 | 0.54 | 16.11 | Read pass 1 |
| FUSION2 `canopymodel` (1 m CHM) | 0 | 13.39 | 0.08 | 13.36 | Read pass 2 |
| FUSION2 `canopystats` (20 m) | 0 | 0.28 | 0.03 | 0.27 | Reads 1 m CHM |
| FUSION2 `topometrics` (9 terrain bands, 20 m) | 0 | 0.84 | — | — | Rerun with `/metrics:...,profile,plan` |
| FUSION2 `qareport` | 0 | 11.87 | 0.03 | 11.83 | Read pass 3 |
| FUSION2 `intensityimage` (1 m) | 0 | 11.98 | 0.10 | 11.95 | Read pass 4 |
| **FUSION2 total (6 tools above)** | 0 | **54.49** | 0.54 max | — | **4 separate LAZ reads (~48 s reading)** |
| FUSION2 `flightlines` on `TC_1372.laz` (32.3 MB) | 0 | 3.40 | — | — | Separate test (NAIP3D has no return-1 points) |

Key finding: Lazuli's single-pass multi-product run finishes in **half the time** (`27.07 s` vs. `54.49 s`) of running separate FUSION2 tools, because decompressing the LAZ file four times dominates the separate-tool total. A one-pass reader feeding multiple products inside FUSION2 would remove that 27 s duplicate read cost without adopting Lazuli's higher memory footprint.

### B5 — Raster output format and read time (`laz_region`, 187 bands, 615 x 615)

| Format | Files | Disk size, MB | Full-band `rasterio` read, s | Write overhead |
|---|---:|---:|---:|---|
| Lazuli compressed product files | 8 | 122.87 | 6.63 | Included in 63.15 s |
| FUSION2 tiled merged GeoTIFF | 1 | 146.88 | 1.54 | Included in 262.18 s |
| FUSION2 file-parallel GeoTIFF | 1 | 147.34 | 2.11 | Included in 44.76 s |
| FUSION2 file-parallel COG (`/cog`) | 1 | 148.16 | 2.93 | +9.57 s (54.33 s total vs. 44.76 s) |
| FUSION2 tiled VRT (tiles + VRT) | 49 + 1 | 151.47 | 14.34 | Fastest to skip merge, slowest full read |

FUSION2's single GeoTIFF is 19% larger than Lazuli's 8 compressed files (`147.3 MB` vs. `122.9 MB`) but reads **3.1x faster** in `rasterio` (`2.11 s` vs. `6.63 s`). `/cog` adds only 0.8 MB (0.6%) and 9.6 s write time to produce cloud-ready overviews.

### Lazuli block-run overhead profile (`--block-size 50`, `real_data.laz`)

4 tiny 10 x 10-cell blocks (539,749 points total) ran sequentially in **29.28 s**:

| Block | Start | End | Elapsed, s |
|---|---|---|---:|
| `block_r000_c000` | 01:46:31 | 01:46:38 | 7 |
| `block_r000_c001` | 01:46:38 | 01:46:46 | 8 |
| `block_r001_c000` | 01:46:46 | 01:46:53 | 7 |
| `block_r001_c001` | 01:46:53 | 01:46:59 | 6 |

Inside `block_r000_c000`, actual point-metric computation took **0.014 s** (14 ms). The other **~7 s** went to repeated per-block startup and housekeeping: spawning `Lazuli.exe`, loading `proj.db`, validating CRS metadata, opening `lazuli_diagnostics.gpkg`, writing **two** PDF reports (`Lazuli_Metadata.pdf` and `Lazuli_Metadata_FINAL.pdf`), and saving 46 output/parameter files per block. In addition, `BlockRunner.cpp` executes blocks strictly one at a time, and currently refuses trees, QA report, flightlines, and all intensity, color, and near-infrared band metrics. Also note that `Lazuli.exe` printed its full console log twice when stdout was redirected.

## 4. Decision Table for All 20 Shared Features

| # | Feature | FUSION2 today | Lazuli today | Evidence | Decision | Port before removal | Remove after port |
|---:|---|---|---|---|---|---|---|
| 1 | Point file reader | LASzip (`LASPointCloud.cpp`); LAS, LAZ, COPC spatial index, full damage/truncation checks, GeoKey + extended WKT CRS | lazperf (`LasIO.cpp`, `CurrentLasPoint.cpp`), 4 MB read buffer, SEH crash guard (MSVC-only) | Faster on `laz_tile` (16.3 s vs. 20.5 s) and `laz_region` (44.8 s vs. 63.2 s); handles COPC, extended WKT, and truncated LAZ portably on Windows and Linux | **Keep FUSION2 (LASzip)** | Port Lazuli's read-buffer sizing tests and unusual-header test cases | `lazuli/src/gis/src/LasIO.*`, `CurrentLasPoint.*`, `LasReader.*`, `lazperf` dependency |
| 2 | Reading order | File-parallel default in `gridmetrics`; tiled fallback for low memory | File-parallel across all products | FUSION2 file-parallel 29% faster and 38% less RAM than Lazuli on 36 files; tiled mode 5.9x slower | **Keep FUSION2 file-parallel + tiled fallback** | Parallelize header scan and reuse scanned headers (done on `unified/section6-fixes` `078996b`) | Duplicate file-dispatch loop in `LazuliController.cpp` (once U12 merges) |
| 3 | One large file on many threads | Single-thread in single-file mode; COPC chunk reading supported | Single-thread per file | 16.3 s (FUSION2) vs. 20.5 s (Lazuli) on 17.1M points; neither parallelizes one plain LAZ | **Keep FUSION2** (future: chunk-parallel COPC or tiled split) | None required for U14 | None |
| 4 | Several products in one pass | Separate tools re-read LAZ files (4 reads = 54.5 s on `laz_tile`) | One read feeds all products (27.1 s on `laz_tile`) | 2x faster elapsed time on multi-product run | **Adopt Lazuli design inside FUSION2** (new `multi` / pipeline single-pass reader) | Port handler registration pattern (`ProductHandler` interface) into `libfusion_core` | Redundant Lazuli point-metric/CSM/topo dispatch once FUSION2 single-pass exists |
| 5 | Memory for canopy heights | `CellAccumulator` per-cell vectors (`gridmetrics.cpp`) | `FileCellAccumulator` batched 64 MB arrays | FUSION2 used 8.18 GB peak vs. Lazuli 13.17 GB on `laz_region` (Lazuli holds batches longer across files) | **Keep FUSION2 `CellAccumulator`** | Benchmark Lazuli's `FileCellAccumulator` batching if a future 100k-cell block hits memory pressure | `lazuli/src/run/FileCellAccumulator.*` |
| 6 | Point metric formulas | Original (`PointCloudStats.cpp`, `HeightRounding.cpp`) | Ported copy (`FusionPointStats.*`, `PointMetricCalculator.*`) | 187/187 bands agree to `6e-08` (`laz_tile`), `0.0` (`real_data.laz`), and 1 boundary cell (`laz_region`) | **Keep FUSION2** | None | `lazuli/src/run/FusionPointStats.*`, `PointMetricCalculator.*`, `PointMetricHandler.*` |
| 7 | Planning and tiling | `BatchPipeline`, `TilePointSource`, `StagePlan`, `GridOriginOptions`, overhang refusal (`1385e42`) | Whole-area layout + sequential `BlockRunner` | Lazuli blocks spend ~7 s overhead each and refuse trees/QA/flightlines/band metrics | **Keep FUSION2 `pipeline` planner** | Keep `Lazuli` `GridWindow` concept only as unit test reference; keep `pipeline`'s fixed `/tileorigin` and overhang guard | `lazuli/src/run/BlockRunner.*` |
| 8 | Resume and failure handling | `src/libfusion_core/RunFolder.cpp` + `PipelineState.cpp` (append-only CSV, atomic JSON, lock file) | Two separate copies: `lazuli/src/utils/RunFolder.cpp` (UI reader) and `BlockRunner.cpp` (block writer) | Three implementations exist for one format (`run_folder_format.md`); `RunFolder.cpp` in FUSION2 handles all exit codes 0–3, cut-off rows, and settings diffs | **Keep FUSION2 `RunFolder.cpp` + one shared reader for UI** | Port Lazuli UI polling (`_pollGrowing` for 100k-tile runs) into shared library when U12 joins the build | `BlockRunner.cpp` writer/reader; duplicate JSON/CSV parsing in `lazuli/src/utils/RunFolder.cpp` |
| 9 | Progress and messages | Console status lines + `pipeline_state.csv` | GUI map, stage list, warnings list fed by `RunFolder` | Both read `run_folder_format.md`; GUI stays responsive on large runs | **Combine: FUSION2 writes state + `PROGRESS` lines; Lazuli UI displays** | Add `/progress` protocol in U7 | Duplicate status formatting helpers |
| 10 | Raster output | `GDALRaster` + `RasterFileWriter` (atomic temp->rename, BigTIFF `IF_SAFER`, optional `/cog`, VRT mosaic) | `GeoTiffWrapper` / `RasterAlgos` (tiled compressed GeoTIFF, 19% smaller but 3.1x slower to read) | 147.3 MB / 2.11 s read (FUSION2 GTiff) vs. 122.9 MB / 6.63 s read (Lazuli 8 files); COG 148.2 MB / 2.93 s read | **Keep FUSION2 `RasterFileWriter` + adopt ZSTD/DEFLATE compression option** | Check Lazuli compression creation options (`COMPRESS`, `PREDICTOR`) for optional smaller tiles | `lazuli/src/gis/src/GeoTiffWrapper.hpp` |
| 11 | Output names, folders, and bands | One folder per tool or `<output>/<stage>.vrt` | One folder per product (`PointMetrics/AllReturns/*.tif`) | FUSION2 single multiband file reads 3.1x faster and avoids 8-file scatter | **Keep FUSION2 multiband-per-stage layout** | Record final scheme in `docs/output_layout.md` before U11 | Legacy `--legacy-metric-files` mode |
| 12 | Coordinate systems and units | `CoordRef`, `CoordTransform`, `LasCrs` (`OutputWktFromLasHeader`), `CrsOptions` | `CoordRef`, `CrsValidator`, `VertUnitsCheck` | Both pass mixed-CRS tests; Lazuli has extra neighbor-CRS and vertical-unit diagnostic checks | **Combine: keep FUSION2 core + port Lazuli checks** | Port `CrsValidator` neighbor consistency check and `VertUnitsCheck` into `libfusion_core` | Duplicate `lazuli/src/gis/src/CoordRef.*`, `CoordTransform.*` (after U12) |
| 13 | Ground model use | `GDALRaster` window cache + `BilinearSampler` + VRT directory mosaic | `DemParameter` + `DemAlgorithm` (multiple DEMs, fill/priority algorithms) | FUSION2 ground windowing avoids reading full national DTMs; Lazuli supports multi-DEM priority cleanly | **Combine: keep FUSION2 window cache + port DEM priority rules** | Port Lazuli multi-DEM selection/overlap test cases | Duplicate raster elevation sampling in `DemParameter` |
| 14 | Canopy surface and gap filling | `canopymodel` + `ChmSmoothing` (separable O(W) filter) | `MaxPoint`, `FillCsm`, `SmoothCsm`, `SmoothAndFill` | Lazuli has richer gap-filling choices not yet in FUSION2 | **Defer removal to U3; keep FUSION2 host + port Lazuli fill algorithms** | Port `FillCsm` and `SmoothAndFill` in U3 | Duplicate `MaxPoint` / `SmoothCsm` after U3 |
| 15 | Tree tops and crowns | `canopymaxima`, `treeseg` (one segmentation method) | `HighPoints`, `McGaugheySegment`, `WatershedSegment` (two distinct methods) | Distinct segmentation algorithms are not duplicates; both methods stay as user choices | **Defer removal to U3; port both methods to FUSION2** | Port `WatershedSegment`, `McGaugheySegment`, and crown polygon GeoPackage output in U3 | Duplicate `HighPoints` once ported |
| 16 | Terrain products | `topometrics` (all 9 products, CRS conversion, `/cellsize`, `/extent`, `/align`) | `TopoHandler` | Matches Lazuli within 6e-05 (elevation) and 7.6e-06 (slope) on all 9 products; 0.84 s on `dtm_m.tif` | **Keep FUSION2 `topometrics`** | None | `lazuli/src/run/TopoHandler.*` |
| 17 | Canopy surface summaries | `canopystats` (max, mean, stddev, corrected rumple 1.00000) | `CsmHandler` summary bands (rumple bug in older releases, fixed on this branch) | Matches Lazuli within 1.3e-05 on max/mean/stddev; `canopystats` rumple verified 1.00000 | **Keep FUSION2 `canopystats`** | None | Summary calculations inside `lazuli/src/run/CsmHandler.*` |
| 18 | Area-of-interest masks | `SpatialMask` (basic polygon/extent in two tools) | `AoiClipper` + `AoIParameter` (buffer, drop holes, invert, hard post-run clip) | Lazuli's implementation is complete across all outputs | **Keep Lazuli AOI design, port to FUSION2 (U4)** | Port `AoiClipper` options (buffer, drop holes, invert, clip) into `SpatialMask` in U4 | Duplicate basic polygon logic once unified |
| 19 | Settings files | Command-line switches only (U7 adds `/settings:<file>`) | `.ini` files parsed by Boost program options | Two formats cannot stay; U7 unifies on one format shared by CLI and GUI | **Replace in U7** | Keep strict unknown-setting rejection rule from `LazuliParameters.cpp` | Boost program options `.ini` parser after U7 |
| 20 | Logs and run report | Console text + `run_info.json` + `pipeline_state.csv` + `input_files.csv` | `processingLog.txt` + `lazuli_diagnostics.gpkg` + two `MetadataPdf` files (libharu) | Generating PDFs and GPKG per block adds ~7 s overhead to tiny blocks | **Combine: FUSION2 run-folder logs per tile; Lazuli PDF + diagnostic GPKG once per whole run (U6)** | Move `MetadataPdf` and `DiagnosticGeopackage` to end-of-run summary tools fed by `run_folder_format.md` | Per-block PDF/GPKG creation inside `LazuliController` |

## 5. Recommended Removal Order (After Sign-Off)

Remove one feature per commit after Jacob approves this table, running all unit and Python tests after each removal:

1. **Terrain and canopy summaries** (`TopoHandler`, `CsmHandler` summary metrics) — FUSION2 already matches and has zero remaining ports.
2. **Block runner duplicate run-folder writer** (`BlockRunner.cpp`) — superseded by FUSION2 `pipeline` + `RunFolder.cpp`.
3. **Point metric formulas and `FileCellAccumulator`** (`FusionPointStats`, `PointMetricCalculator`, `PointMetricHandler`, `FileCellAccumulator`) — FUSION2 already matches on 187 bands and is faster with lower peak RAM.
4. **Coordinate system checks** — after porting `CrsValidator` neighbor check and `VertUnitsCheck` into `libfusion_core`.
5. **Canopy surface gap filling and trees** — after U3 ports `FillCsm`, `SmoothAndFill`, `McGaugheySegment`, and `WatershedSegment`.
6. **AOI masking** — after U4 ports `AoiClipper` features into `SpatialMask`.
7. **Reader and raster writer** — after porting multi-product single-pass dispatch and optional compression settings into `libfusion_core`.
8. **Settings files and report generation** — in U7 and U6, leaving one CLI/GUI settings format and whole-run-only PDF/GeoPackage reports.
