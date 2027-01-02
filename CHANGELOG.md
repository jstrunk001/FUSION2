# Changelog

Notable changes to the FUSION2 tool suite, one section per published
version. Format loosely follows [Keep a Changelog](https://keepachangelog.com/).
Versions match the `VERSION` set in `CMakeLists.txt`'s `project()` call,
which `build.ps1` reads to build each release's tag and title -- see the
README's "Distributing built tools" section.

## [Unreleased]

- U14 removal 3: removed Lazuli's duplicate point-metric engine
  (`PointMetricHandler`, `PointMetricCalculator`, `FusionPointStats`,
  `FileCellAccumulator`, and their two test files); use FUSION2
  `gridmetrics` and `pipeline`.
- U14 removal 2: removed Lazuli's duplicate `BlockRunner` and its
  `--block-size` / `--block-window` hooks; use FUSION2 `pipeline` (Lazuli's
  Pipeline tab and `RunFolder` reader stay intact).
- U14 removal 1: removed Lazuli's duplicate terrain handler (`TopoHandler`)
  and canopy surface summary bands (`MaxCSM`, `MeanCSM`, `StdDevCSM`,
  `RumpleCSM` in `CsmHandler`); use FUSION2 `topometrics` and `canopystats`.
- Fixed remaining open Section 6 items:
  - `gridmetrics` now takes the union of RGB/NIR channels across all readable
    input files in mixed-format folders and records each channel only from
    files whose point format carries it (no zero-fill from non-spectral files).
  - `TilePointSource` isolates split-file errors per tile (with unit test
    coverage) so healthy sibling tiles complete and `pipeline` exits with 2.
  - Header scanning is parallelized in `ScanInputFiles`, `ResolveProjectExtent`,
    and `SurveyPointFiles`, and `pipeline` / `gridmetrics` reuse scanned
    headers instead of re-opening every input file.
  - `flightlines` splits sparse centerlines on time gaps (> 0.5 s) and spatial
    jumps (> 500 m) into separate `MultiLineString` parts.
  - `pipeline` registers `canopystats` and `intensityimage` (with
    `/gridorigin`), and forwards `topometrics` options (`/metrics`, `/angle`,
    `/tpiradius`, and `/topocellsize` -> `/cellsize`).
- Added U14 shared-feature benchmarks (`tests/python/u14_benchmark.py`) and
  decision report (`docs/feature_choices.md`, `docs/feature_choices_v2.docx`).
- Rasters made from a LAS file that states its coordinate system only as
  GeoTIFF keys now carry that system. `canopymodel`, `groundfilter`,
  `densitymetrics`, `returndensity`, and `gridmetrics` left it empty. With the
  system known, `gridmetrics` also rounds heights for these files as it does
  for all others, which moves `ht_*` values by up to 1 cm (1/32 ft in feet).
- `pipeline` stops before it starts when cells would reach past a tile further
  than `/buffer` does. Those cells were missing points, and replaced the
  neighboring tile's complete cells in the mosaic without any message. It
  happened when the tile size or `/extent` was not a whole multiple of the
  cell size and the buffer was small.
- An unexpected error while `pipeline` or `gridmetrics` splits an input file
  among tiles now fails the tiles that need the file, not the whole run.
- Added `/gridorigin:X,Y` and `/extent:LLX,LLY,URX,URY` to `canopymodel`,
  `groundfilter`, `densitymetrics`, `returndensity`, and `gridmetrics`
  (single-file mode, which already accepted `/extent` in folder mode).
  `pipeline` now passes `/gridorigin` to all five point-to-raster stages so
  neighboring tiles share exact cell edges with zero sub-cell offset, and
  `GDALRaster::CropToExtent` formats bounds at full double precision.
  Cell lookup in these tools now uses `std::floor` so out-of-extent points
  are never truncated into cell 0.
- `topometrics` computes every terrain product Lazuli does. `/metrics` picks
  them: mean elevation, slope, aspect, curvature, profile and plan curvature,
  solar radiation index, ruggedness, and topographic position at the radii
  in `/tpiradius`. `/angle:radians` changes the unit of slope and aspect.
  `/cellsize`, `/extent`, or `/align` averages the ground raster to larger
  cells first. On a shared test grid, every product equals Lazuli's to within
  rounding.
- Aspect is now empty on exactly level ground, where it used to be 270.
  Other default `topometrics` and `gridsurfacestats` values are the same as in
  0.0.8.
- New tool `canopystats`: maximum, mean, standard deviation, and rumple of a
  canopy surface raster in larger cells.
- `topometrics`, `canopystats`, and `gridsurfacestats` read a raster in another
  coordinate system or height unit: `/outcrs`, `/incrs`, `/noautoz`, and
  `/outcellsize`. The raster is resampled once, before anything is computed.
  A `gridsurfacestats /reference` raster may be in another system than the
  surface; `/dtmcrs` names it when the file does not.
- `topometrics` and `gridsurfacestats` return an error code when an output
  cannot be written.
- `pipeline` runs can be stopped and resumed without mixing results:
  - A rerun compares its settings with those the finished tiles were made
    with. When one differs, it stops before processing anything and names the
    setting with its old and new value. Before, a rerun with another
    `/cellsize` skipped every tile and reported success. `/rebuild` redoes
    every tile; a later stage can be added without redoing earlier ones.
  - A new or changed input file redoes only the tiles it touches. When it
    moves the tile grid, the run stops and gives the `/extent` that keeps it.
  - `/tileorigin:x,y` uses fixed tiles, whose names and edges do not depend on
    the project area, for projects that grow.
  - `pipeline_state.csv` is only added to, one line per change, so a crash
    costs at most one line. Run folders from earlier versions are refused and
    left unchanged; use a new `/output` folder.
  - `run_info.json`, `tiles.csv`, and `input_files.csv` describe the run for
    other programs (`docs/run_folder_format.md`). `/plan` writes them without
    processing. A file named `stop.request` in the processing folder ends the
    run after the tiles in progress.
  - Exit codes: 0 finished, 1 could not run, 2 finished with a failed tile or
    an unreadable input file, 3 stopped on request.
  - Tiles without points are `no_data` instead of failures, so they no longer
    make the run fail, block `/cleanup`, or come back with `/retryfailed`.
  - An error in one tile is recorded as that tile's failure and the others go
    on. Stopping `pipeline` by force also ends the tools it started. Only one
    run can use a processing folder at a time.
  - `/cleanup` keeps the processing folder when it holds the only copy of a
    result: tiles behind a `.vrt` without `/merge`, or a stage's point files.
- `pipeline` accepts `/outcrs`, `/incrs`, `/dtmcrs`, and `/noautoz`. Points are
  converted when a tile is cut out, with `gridmetrics`' rules for files in
  different systems, and every tile declares the run's coordinate system. A
  `/ground` raster in another system works with `gridmetrics`; with
  `canopymodel` and `densitymetrics` the run stops and says what to do.
- Damaged and unreadable point files are named, with the points expected and
  read, by every tool that reads point clouds, and the run ends with exit
  code 2. Before, a LAZ file cut to half its length was read up to the cut
  with no message and exit code 0. `/strictinput` stops at the first such file
  with exit code 1.
- A tool given several files skips one it cannot open and processes the rest
  (exit code 2). Before, `canopymodel`, `clipdata`, and the other tools that
  merge files stopped with exit code 1.
- A COPC file whose index was cut off is read from start to end, so its
  missing points are found. Before, it gave no points and no message.
- `gridmetrics` on a folder writes `input_files.csv`, listing the condition of
  every input file (`docs/run_folder_format.md`).
- `gridmetrics` writes each raster under a temporary name and renames it when
  complete. Rasters that cannot be created, written, or closed, and failed
  tiles, now give a nonzero exit code; `canopymodel`, `groundfilter`,
  `returndensity`, and `densitymetrics` also return 1 when their raster
  cannot be written.
- GeoTIFFs over 2 GB before compression are written as BigTIFF, in every tool
  and in merged mosaics. A compressed file over 4 GB failed before.
- A coordinate system stored after the points (an extended record, allowed in
  LAS 1.4) is read. Before, such a file was treated as declaring none, and
  `/outcrs` left its points where they were. A file whose extended records lie
  outside the file is reported as damaged, and is not converted unless `/incrs`
  gives its system.
- With `/outcrs`, each file that declares no coordinate system is named (the
  first ten on the console, all in `input_files.csv`).
- `gridmetrics /cog` writes cloud-optimized GeoTIFFs.
- The bundled GDAL now includes the GeoPackage and SQLite drivers, so tools can
  write vector layers to GeoPackage (`include/fusion/vector/GeoPackageWriter.h`).
  Each `.exe` grows by about 1.3 MB. `build_gdal_minimal.ps1` rebuilds an older
  install by itself, and `-Jobs` limits its compile jobs.
- New tool `qareport`: pulse density, ground return, and flightline rasters with
  a summary table measured against a target density.
- New tool `flightlines`: the center line and extent of each flightline in a
  GeoPackage.
- New tool `intensityimage`: mean return intensity on a fine grid, with an
  optional cutoff by height above ground.
- These three tools take a file or a folder, convert coordinate systems as
  `gridmetrics` does, accept cell sizes with a unit (`10m`, `30ft`, `30usft`),
  and return exit code 2 when an input file was damaged or unreadable.

## [0.0.8] - 2026-12-25

- `gridmetrics` and `cloudmetrics` read inputs in different coordinate systems (CRS):
  - `/outcrs`, `/incrs`, `/dtmcrs`, and `/noautoz` work for a single point
    cloud, a folder of point files, a single raster, and a folder of rasters.
    Each point file converts to the output CRS as it is read; each pixel
    center of a raster converts the same way, with the pixel value as the
    height.
  - `/incrs` gives the CRS to assume for every input file (point clouds and
    rasters), in place of what each declares, and supplies one for files that
    declare none. `/dtmcrs` does the same for the `/ground` elevation raster.
  - A folder whose files declare different CRSs (or height units) no longer
    needs `/outcrs`: with none given, the files are converted to the system
    most of them declare (the first listed wins a tie), and one warning names
    the systems found and how many files are converted. A file that declares
    no CRS is read as already in the target, with a warning.
  - A `/ground` raster in a different CRS or height unit than the points is
    read at each point converted to the raster's CRS (the raster is not
    resampled), and the sampled height is converted to the points' height
    unit. With no `/outcrs` a mismatch prints one warning and converts.
    `/noautoz` leaves the heights in the raster's unit. A raster or point
    cloud that declares no CRS next to one that does prints a warning that
    nothing was converted.
  - `/extent` is in the output CRS. A raster folder in more than one CRS is
    not mosaicked; each raster is read on its own. `cloudmetrics /shape`
    polygons are used as given and must be in the system the points are read in.
  - With no CRS differences and no CRS option, behavior is unchanged.
  - Not yet converted: the other tools (`canopymaxima`, `treeseg`,
    `topometrics`, `gridsurfacestats`, `groundfilter`, `pipeline`).
- `build.ps1` places every new build on Box, in `coding\FUSION\FUSION2_releases\v<version>\` (the zip plus the extracted files), so each version is available on every computer. An existing version folder is never overwritten, a failed copy prints a warning and the build still finishes, and `-SkipBoxCopy` turns the copy off for test builds.
- The standard build is now MinGW/Rtools; `.\build.ps1 -Toolchain msvc`
  still builds with MSVC and vcpkg. On a NAIP3D DSM tile stored with
  DEFLATE, ZSTD, and LERC, `gridmetrics` from the MinGW build gave output
  identical to the MSVC build's at 1 and 8 threads, in the same run time
  (about 0.3 s). Four fixes made the MinGW build work from a fresh clone:
  it no longer passes the vcpkg toolchain file when vcpkg is installed,
  `build.ps1` builds the minimal LASzip when it is missing,
  `build_laszip_minimal.ps1` compiles LASzip as C++17, and the minimal GDAL
  is built with ZSTD so it reads ZSTD-compressed GeoTIFFs.

## [0.0.7] - 2026-12-11

- `gridmetrics` now uses file-driven parallelism when given a folder of
  LAS/LAZ files, so every worker thread stays busy reading its own input
  file once instead of waiting behind block-by-block tile splitting.
  - Each worker bins its file's points into a private cell grid with no
    locks in the per-point loop; cells covered by one file compute their
    metrics and free point memory immediately, and cells shared across
    file borders merge in deterministic file order as soon as their last
    covering file finishes. The ground raster is cached once and shared
    read-only across all threads.
  - Without `/tilesize`, `gridmetrics` writes the global GeoTIFF directly
    (`project_gridmetrics.tif`, or `project_gridmetrics_merged.tif` with
    `/merge`, or single-band rasters with `/output-mode:singleband`).
    With `/tilesize`, it slices the finished global grid into
    `tile_XXXX.tif` in parallel, builds `project_gridmetrics.vrt`, and
    (with `/merge`) writes `project_gridmetrics_merged.tif` directly from
    memory instead of re-reading the tiles through GDAL.
  - Added `/maxmem:<GB>` (default `32`, `0` = unlimited) to cap the
    global output-grid memory before falling back automatically to the
    tiled `BatchPipeline` mode.
  - `/profile` now prints a wall-clock timing breakdown in file-parallel
    batch mode as well as single-file mode.
  - On a 36-file NAIP3D region (6.2 GB LAZ, 20 m cells, 187 bands, 32
    threads, files in disk cache), elapsed time dropped from 253–289 s to
    46.9 s with `/tilesize:2040,2040 /merge` (40.3 s without `/tilesize`)
    with bit-for-bit identical output across all 187 bands.

## [0.0.6] - 2026-12-10

- The height metric bands and columns of `gridmetrics` and `cloudmetrics`
  are renamed from `elev_*` to `ht_*` (`elev_p95` is now `ht_p95`, and
  `elev_profile_area` is now `ht_profile_area`). This breaks scripts that
  read the old names; rename `elev_` to `ht_` in them. The names are
  `ht_*` with or without `/ground`. Without a ground model the values are
  the input Z values as read (elevations above the vertical datum for a
  point cloud), and both tools print a note saying so. `int_*`, stratum,
  cover, and count names are unchanged.
- `ht_stddev` (formerly `elev_stddev`), `int_stddev`, the stratum `_stddev` bands, and the
  skewness, kurtosis, and coefficient of variation built from them now use
  the n - 1 divisor of FUSION 4.40 GridMetrics, the divisor
  `ht_variance` already used. The standard deviation divided by n while
  the variance divided by n - 1, so the standard deviation squared did not
  equal the variance. The standard deviation and CV rise by a factor of
  sqrt(n / (n - 1)) (0.05% at n = 1,000 points, 5.4% at n = 10), skewness
  falls by sqrt((n - 1) / n) (0.05% and 5.1%), and kurtosis falls by
  (n - 1) / n (0.1% and 10%). The
  manual's skewness and kurtosis formulas are corrected to match the code:
  they divide by N - 1, and kurtosis has no "- 3".

## [0.0.5] - 2026-12-09

- `gridmetrics` reads only the part of the ground raster under the input
  (its extent plus one cell size and two ground cells on every side)
  instead of the whole file. A ground model that is a VRT of several DTM
  tiles is mostly outside one input tile: a NAIP3D DSM tile now reads
  about 696 x 697 ground cells instead of up to 13,374 x 13,374. A lookup
  outside that part reads its cell from the file, so the output is
  identical to the bit (12 cases, point clouds and DSM tiles, at 1 and 8
  threads). One DSM tile took 1.1 to 1.7 s instead of 1.9 to 5.4 s (8
  threads, files in memory), and reading new DSM tiles from a RAID array
  with 16 processes, 1.65 tiles per second instead of 1.04.
  `GDALRaster::SetCacheWindow` and `SetCacheWindowForExtent` hold this
  block; the bilinear samplers read from it.
- The tools read GeoTIFFs compressed with ZSTD or LERC (GDAL and libtiff
  are now built with both), and decode DEFLATE with libdeflate. On the
  NAIP-CHM files as stored (DEFLATE), `gridmetrics`' read stage took 0.70 s
  instead of 1.15 s on a 197 MB tile and 0.20 s instead of 0.50 s on a
  small one (1 thread, file in memory). Output is identical to the bit on
  the original files and on every lossless copy (ZSTD, LERC lossless,
  DEFLATE, LZW, uncompressed). A LERC copy with a largest height error of
  1/32 ft is not: most height percentiles move by at most 1/16 ft, but
  cells near `/minht` gain or lose heights, and `elev_mode` and the
  above-mode cover bands change in many cells (19% and 79% of cells on a
  forested DSM tile).
- `gridmetrics` with a single raster input splits the raster's pixels
  among threads (`/threads`, default 4, which previously applied only to
  batch/tiled mode). Each thread takes whole columns of cells, so every
  cell gets its pixels from one thread in the raster's row order, and the
  output is identical to the bit at any thread count (checked on 6 cases
  at 1 to 16 threads). GDAL decompresses with the same number of threads
  unless `GDAL_NUM_THREADS` is set. Each pixel's cell is found from tables
  worked out once per raster row and column. On one NAIP-CHM tile the run
  took 1.62 s at 1 thread, 0.77 s at 4, and 0.47 s at 16, against 1.94 s
  before; on one NAIP3D DSM tile with a ground raster, 2.93 s at 4
  threads against 6.22 s.
- `gridmetrics` rounds heights before the height-distribution metrics by
  default: each height is set to the middle of its 2 cm step (meters) or
  1/16 ft step (feet), so no height moves by more than 1 cm and each
  cell's heights are put in order by counting instead of sorting. Runs
  took 22% less time on 12 NAIP-CHM tiles and 42% less on NAIP3D DSM tiles
  with a ground raster. A 0.5-unit `elev_mode` bin is a whole number of
  steps, so `elev_mode` is unchanged. `/minht`, `/heightcut`, `/strata`,
  and `/outlier` compare unrounded heights, so cover, density, and counts
  are unchanged. `/zexact` keeps heights unrounded. The units come from
  the coordinate system, or from the new `/zunits:m|ft`. Every run writes
  `<name>_gridmetrics_meta.json` (`gridmetrics_meta.json` in batch mode)
  describing the rounding. `pipeline` forwards `/zexact` and `/zunits`.
- `gridmetrics` looks up the ground raster faster, with the same values:
  it reads the ground raster's band from memory directly and, for raster
  input, computes the ground raster's column and row terms once per
  column and once per row.
- `gridmetrics` raster input in single-file mode computes each row of
  cells as soon as the input has been read past it and frees that row's
  heights, so only about one row of cells' heights is held in memory.
- Single-file `gridmetrics` writes the `/surfstats`, `/strataraster`, and
  `/rgbstrata` bands again; they were computed but not written.
- The tools run on the CPU only. A CUDA GPU version of `canopymodel`
  and `gridmetrics` was no faster than the CPU on the NAIP3D and
  NAIP-CHM benchmarks once heights are rounded, and many files run in
  parallel on the CPU outpace one shared GPU. That code is kept on the
  `gpu-cuda` branch and is not part of the release.
- Release tools are built with Microsoft's C++ compiler (MSVC) and static
  GDAL, PROJ, and LASzip from vcpkg (`x64-windows-static`), so each exe
  is self-contained. Without Visual Studio or vcpkg, `build.ps1` falls
  back to the MinGW/Rtools build; `-Toolchain msvc|mingw` overrides the
  choice. Each bundle includes `build_info.txt`, which states how it was
  built.
- `gridmetrics` runs raster input in its tiled mode. Give it a folder of
  rasters (GeoTIFF, `.img`, `.asc`, and similar), or one raster or VRT
  together with `/tilesize`. A folder is mosaicked into
  `input_raster_mosaic.vrt` in the output folder, and each tile reads only
  its own pixels, so a statewide set of canopy height tiles no longer has
  to fit in memory at once. A single raster without `/tilesize` is still
  processed whole.
- New `/nodata-as-zero` option for `gridmetrics` raster input counts
  missing pixels (NaN or the raster's NoData value) as zero-height returns
  instead of skipping them. Use it for canopy height models where a
  missing pixel is bare ground, so cover and density include those pixels.
- `pipeline` can start from a raster. Give `/input` a raster file, a VRT,
  or a folder of rasters, and chain the raster-reading stages
  (`canopymaxima`, `treeseg`, `topometrics`). Each tile crops the buffered
  tile from the input raster instead of clipping a point cloud, and the
  existing tiling, resume, and mosaic steps are unchanged. A stage that
  needs a point cloud is refused for a raster input. Use a `/buffer` wider
  than the largest search window of the stages.
- `cloudmetrics` accepts a raster file, a VRT, or a folder of rasters.
  Each pixel counts as one first return at its center, for the whole
  raster or, with `/shape`, for each polygon. `/nodata-as-zero` works as it
  does in `gridmetrics`.
- `canopymaxima`, `treeseg`, `topometrics`, and `gridsurfacestats` now
  treat NaN pixels as missing. A canopy height model with NaN missing
  pixels previously gave `canopymaxima` one tree of NaN height for every
  missing pixel (147 tree tops from 3 real trees in a test raster).

## [0.0.4] - 2026-11-23

- New `/zmult` and `/zshift` options convert vertical units or move the
  vertical datum on the fly: each final elevation or height is computed as
  `z * zmult + zshift`, so `/zmult:0.3048` converts feet to meters. The
  source files are not rewritten. The options are accepted by
  `gridmetrics`, `cloudmetrics`, `densitymetrics`, `canopymodel`,
  `clipdata`, `filterdata`, `thindata`, `groundfilter`,
  `canopymaxima`, `treeseg`, `topometrics`, `gridsurfacestats`, and
  `pipeline`.
- New `/zmult_ground` and `/zshift_ground` options scale and shift the
  `/ground` raster before it is subtracted from point elevations, for a
  ground raster stored in different units than the point cloud. They are
  accepted by the tools that take `/ground`: `gridmetrics`,
  `cloudmetrics`, `densitymetrics`, `canopymodel`, and `clipdata`.
- Height and elevation thresholds (`/minht`, `/heightcut`, `/outlier`,
  `/minz`, `/maxz`, `/strata`, `/intstrata`, and the `groundfilter`
  vertical parameters) are compared after the transform, so they are in
  output vertical units.
- `filterdata`, `thindata`, `groundfilter`, and `clipdata` write the
  transformed elevations to their output point clouds.
- `pipeline` passes the options to each stage and applies each
  transform once. A stage that reads a raster made earlier in the same
  pipeline does not scale it again, and a stage that reads the ground
  raster from a `groundfilter` stage undoes that stage's transform before
  subtracting it from raw point elevations.

## [0.0.3] - 2026-10-02

- `gridmetrics` accepts a surface raster (a photogrammetric surface model
  or a canopy height model, as GeoTIFF or another GDAL raster) in place of
  a point cloud. Each pixel counts as one return at its centre, with the
  ground raster subtracted when one is given.
- `gridmetrics /profile` prints how long each part of a single-file run
  took: reading the input, assigning points to cells, computing metrics,
  and writing outputs.
- `gridmetrics` batch mode and `pipeline` no longer default to a fixed
  (0,0)-(5000,5000) area when `/extent` is left out. They use the input
  files' combined extent, snapped outward to the cell size, and stop with
  an error when an `/extent` overlaps no input file. Data elsewhere
  previously produced a mosaic of empty tiles and a success message.
- `gridmetrics` batch mode applies a ground raster given as the second
  positional argument. It previously read the ground only from
  `/ground:`, so heights stayed raw elevations. A ground raster that
  cannot be opened now stops the run.
- `gridmetrics` batch mode counts each point in one tile only. Points in a
  tile's buffer up to one cell left of or above it were also counted by
  that tile, adding 3.8% of returns along every seam on a 17-million-point
  test tile.
- `gridmetrics` batch mode writes `/strataraster` bands, as single-file
  mode does, and warns when `/strata` or `/intstrata` is given with no
  raster or table output to hold them.
- Virtual rasters built by `gridmetrics` batch mode and `pipeline`, and
  GeoTIFFs merged from them, carry the tile rasters' band names instead
  of `project_gridmetrics_1`, `_2`, and so on.
- `pipeline` accepts a raster-reading stage after a table stage, as in
  `canopymodel,canopymaxima,treeseg`, and feeds it the most recent
  raster in the chain, so the canopy model is built once for both.
- `pipeline` joins each table stage's per-tile tables in tile order
  rather than the order tiles finished, so repeated runs and runs at
  different `/threads` give identical tables.
- `pipeline` starts its child tools without a console window when their
  output goes to a log file, so a hidden or scheduled run no longer opens
  a window per tile and stage.
- `gridmetrics` batch mode and `pipeline` read each plain LAS/LAZ input
  file once per block of neighbouring processing tiles, instead of once
  for every tile it overlaps. A 2,048 m file under 1,000 m tiles was
  previously decompressed nine times. Each file's points are copied into
  temporary per-tile files (`_tile_points` under the output folder, or
  under `_processing` for `pipeline`), which are removed as each block
  finishes. COPC files still seek to the parts each tile needs.
- The user manual has worked examples, with automated checks, for
  `gridmetrics` on surface rasters, `gridmetrics` batch mode, and the
  `canopymodel,canopymaxima,treeseg` chain.
- `catalog /density` now writes its point-count GeoTIFF on the input's
  real coordinates, with the input's coordinate system attached. It
  previously read both from the point reader after closing it, which
  reset them, so the raster landed at (0, 0) with no coordinate system.
  Points lying exactly on the input's maximum-X or minimum-Y edge are now
  counted in the last column or row instead of being dropped. The raster
  code moved to `fusion::lidar::WritePointCountRaster`, with tests.
- Options written as `--name=value` now work. The argument parser kept
  one of the two dashes in the option name, so every tool ignored
  `--output=...`, `--cellsize=...`, and the like, used its defaults, and
  still reported success. `/name:value` and `-name value` were
  unaffected.
- Help text and console messages no longer label heights, cell sizes, and
  voxel sizes as meters; the tools use the input's own units.
  `pipeline`'s description names the FUSION2 tools.
- The PDF manual is now the FUSION2 User Manual (`FUSION2_Manual.pdf`), a
  Quarto book covering installation, a quick start, the conventions every
  tool shares, a worked example for each of the 15 tools (commands,
  options, and figures from one example tile), the option reference with
  each tool's built-in help, metric definitions, the unit tests, and the
  automated checks on the example tile. It replaces
  `FUSION_Documentation.pdf`, which held only the overview page.
- `build.ps1` stops if compilation or any unit test fails, and saves the
  unit-test results and each tool's help text for the manual.

## [0.0.2] - 2026-09-26

- Ground-height lookups (`GDALRaster::GetElevation`, used by every tool that
  reads a ground DEM) now give a point up to one cell past the right or
  bottom edge of the DEM the edge value, as they already did past the left
  and top edges. Such points previously got no ground height.
- Added tests for ground-height lookups near raster edges and nodata cells,
  surface-statistics volume units and patchy grids, and the `pipeline`
  stage list's `densitymetrics` entry.
- `groundfilter` now classifies ground with the Kraus & Pfeifer iterative
  robust filter (legacy FUSION's `/gparam`, `/wparam`, `/aparam`,
  `/bparam`, `/iterations`, `/tolerance`, plus `/filtercell`,
  `/coarsecell`, `/coarsecut`) and fills DEM cells that hold no ground
  point. It previously took the lowest return in each cell, which put
  canopy into the DEM wherever a cell had no ground return and left empty
  cells as nodata. `/output-points` now writes the points the filter
  classified as ground (as class 2) rather than points already classed 2
  in the input.
- LAZ output in LAS 1.4 point formats 6-10 was corrupt (readers decoded
  only the first few dozen points); uncompressed output and LAS 1.2
  formats were unaffected.

- Renamed the project from "FUSION Update" (`fusion_update`) to FUSION2,
  matching the GitHub repository name: CMake project name, `vcpkg.json`
  name, LAS header generating-software field, docs, and source headers.
  `build.ps1` now builds under `%LOCALAPPDATA%\FUSION2_build` and names
  bundles `FUSION2_tools_v<version>.zip`. `speed_benchmark.qmd` records
  the new tools as `fusion2`; `fusion_evaluation_report.qmd` still reads
  earlier results labeled `fusion_update`.
- Point cloud outputs (`filterdata`, `thindata`, `clipdata`,
  `groundfilter /output-points`, `pipeline` tile clips) now keep the
  input's header global encoding bits (GPS time type; WKT flag) and its
  GeoTIFF-key coordinate system VLRs. Without the WKT flag, lidR/rlas
  treated outputs as having no coordinate system; files that stored
  their coordinate system as GeoTIFF keys lost it entirely.
- `groundfilter /output-points` now carries the input's coordinate system
  (its header was previously built field by field and omitted it).
- Build links under Rtools 4.5: nghttp2, psl, brotli, and deflate are added
  to the static link group when the toolchain provides them.
- `build_gdal_minimal.ps1` replaces a vendored `proj.db` that no longer
  matches the newest Rtools' PROJ, instead of keeping a stale copy.
- Added a `gridmetrics /intstrata` output (CSV columns and raster bands),
  opt-in `/output-table` (CSV or SQLite) and `/noraster` switches across
  the raster tools, and `clipdata /shape`, `/multifile`, `/outside`.

## [0.0.1] - 2026-09-09

First draft release of the tool bundle as a GitHub Release asset
(`tools-v0.0.1-20260909-124109`).

- Added a shared `PointFilter` module (elevation, return-number,
  classification, and scan-angle filtering) used across the point cloud
  tools.
- Added a lightweight, assert-based test harness under `tests/cpp/`,
  registered with CTest -- no GoogleTest/Catch2 dependency.
- Corrected the project version (previously `5.0.0`, a placeholder) so
  release tags and titles reflect this being the first draft release.
- Linked the `FUSION2-examples` companion repository from the README.
