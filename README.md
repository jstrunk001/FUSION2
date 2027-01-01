# FUSION2 - Forest Monitoring Point Cloud Processing Tools (GDAL & Native LAS/LAZ Point Cloud Engine)

<a href="https://raw.githubusercontent.com/jstrunk001/FUSION2/master/docs/assets/fusion2_logo.png" title="Open the full-size logo"><img src="docs/assets/fusion2_logo.png" alt="FUSION2 Logo" width="130" align="right"/></a>

Command line tools for processing Lidar point clouds for forest analyses. GDAL-based raster handling & native LAS/LAZ/COPC point cloud suite of forest monitoring focused point cloud processing tools. These tools are derived from the stand-alone command-line programs in legacy FUSION (version 4.40), prepared by Bob McGaughey ([USDA Forest Service / PNW Research Station](https://research.fs.usda.gov/pnw/products/dataandtools/fusion/ldv-lidar-processing-and-visualization-software-version-440)). This fork replaces the legacy binary `.dtm` raster format with native GDAL dataset (tiff only) reading and writing and native LAS/LAZ point cloud I/O, with accelerated COPC read support in `gridmetrics`'s batch mode.

See the companion [`FUSION2-examples`](https://github.com/jstrunk001/FUSION2-examples) repository for example workflows and small sample datasets that exercise these tools end to end.

### Two programs in one folder

One build makes two programs and puts them in the same folder:

- **The FUSION2 tools** are command-line programs, one per task (`gridmetrics.exe`, `canopymodel.exe`, and so on). Most of this page describes them.
- **Lazuli** (`Lazuli.exe`) is a program with a window for processing whole projects of point clouds or height rasters. The user picks input folders, an output coordinate system, and products, then follows progress on a map of tiles. It also runs from the command line with options or a saved settings file. Lazuli has its own processing code; it does not call the FUSION2 tools in this version. Its source is in [`lazuli/`](lazuli/), with its own [readme](lazuli/readme.md) and license.

Double-click `Lazuli.exe` to open the window. `Lazuli.exe --help` lists the command-line options.

Each program keeps its own coordinate system database: the FUSION2 tools read `proj_data/proj.db` beside them, and Lazuli carries its own inside the exe and unpacks it on first use to `%LOCALAPPDATA%\Lazuli\runtime`. Do not put a `proj.db` directly beside `Lazuli.exe`; Lazuli would use it in place of its own. Lazuli writes its session settings (`lazulirecent.ini`, `lazulirecent_dirs.ini`) beside the exe.

### Documentation

The **FUSION2 User Manual** ([`docs/pdf/FUSION2_Manual.pdf`](docs/pdf/FUSION2_Manual.pdf), also included in every release zip) covers installing the tools, a quick start, the conventions every tool shares, a worked example for each of the 15 tools (the exact commands, what each option does, and figures of the output from one example lidar tile), the full option reference, metric definitions, and the unit tests and automated output checks run on every build.

The manual is a Quarto book in [`docs/`](docs/). `build.ps1` renders it to an HTML site (`docs/output/`, not tracked) and the PDF, after running the unit tests and saving each tool's `/?` help text into `docs/generated/`. The worked examples' commands, figures, and check tables in `docs/examples/` are exported from FUSION2-examples: run its `005_example_all_tools.qmd`, then `007_export_fusion2_docs_assets.qmd`, then rebuild.

### Access FUSION2 built tools (download pre-built binaries)

The most convenient way to get started is to download a pre-built toolset from the [FUSION2 GitHub Releases page](https://github.com/jstrunk001/FUSION2/releases). With minimal static profile and symbol stripping, each tool is about 26 MB and `Lazuli.exe` about 41 MB (a zip of about 195 MB in all), with no DLLs to install.

Built bundles are published as **GitHub Release assets**:
- `build.ps1 -Publish` zips the current `bin/` contents, uploads the zip to a new GitHub Release tagged `tools-v<version>-<timestamp>`, and cleans up the previous release tag.
- To download pre-built binaries, visit the repository's [Releases page](https://github.com/jstrunk001/FUSION2/releases).


## Key Features

1. **Native GDAL Raster Infrastructure & Dynamic DTM Mosaics**:
   - Replaces legacy binary `.dtm` raster format with native GDAL dataset reading and writing.
   - Reads any GDAL-supported ground surface DEM (GeoTIFF `.tif`, ERDAS Imagine `.img`, ENVI, AAIGrid, etc.).
   - Automatically mosaics directories of ground DTM raster tiles into in-memory virtual rasters (`.vrt`) on the fly across tools accepting ground DEM inputs (`cloudmetrics`, `canopymodel`, `gridmetrics`, `clipdata`, `pipeline`).
   - Outputs single-band or multi-band GeoTIFF rasters with GDAL band descriptions (e.g. `ht_mean`, `ht_p95`, `canopy_cover`, `point_density`).
   - Supports on-the-fly vertical unit scaling and datum shifting (`/zmult`, `/zshift`) and independent ground DEM scaling/shifting (`/zmult_ground`, `/zshift_ground`) without rewriting source files.
   - Every raster-producing tool (`gridmetrics`, `densitymetrics`, `canopymodel`, `groundfilter`, `returndensity`, `topometrics`, `canopystats`, `gridsurfacestats`) can also write its per-cell values as a CSV or SQLite table via `/output-table:<path.csv|.sqlite>`; `/noraster` skips the GeoTIFF entirely and must be paired with `/output-table`, since a run needs at least one output.
2. **Direct `.las` and `.laz` Point Cloud I/O with Directory Streaming**:
   - Built-in reading and writing of standard `.las` (versions 1.0 - 1.4) and compressed `.laz` point cloud formats using static `LASzip`.
   - All point cloud tools (`cloudmetrics`, `canopymodel`, `gridmetrics`, `clipdata`, `groundfilter`, `returndensity`, `thindata`, `filterdata`, `catalog`, `pipeline`) accept individual `.las`/`.laz` files OR directories of point clouds with seamless multi-file streaming.
   - COPC files are read-only (no COPC output format) -- since COPC is backward-compatible LAZ, any tool above can read one sequentially like a plain `.laz` file, but only `gridmetrics`'s batch/tiled mode uses the file's own COPC chunk index to seek directly to the chunks overlapping each tile instead of reading the whole file.
3. **Individual Tree Detection & Crown Segmentation**:
   - **`canopymaxima`**: Variable Window Local Maxima (VLM) individual tree top detector on CHM rasters.
   - **`treeseg`**: Watershed region-growing individual tree crown segmentation and per-tree point clipping.
4. **Comprehensive Lidar & Terrain Analytics Suite**:
   - `gridmetrics.exe` generates rasters of point clouds statistics like 90th percentile height and proportion of returns above a height threshold -- either for a single file, or tiled/buffered/mosaicked across a whole directory (see its batch/tiled mode below). Single-file and batch/tiled mode compute the identical full metric set (elevation stats, `/rgb`, `/strata`/`/intstrata`, `/rgbstrata`, `/surfstats`, `/exp`) and can both export it as a per-cell `/output-table` CSV or SQLite table alongside (or, with `/noraster`, instead of) the raster.
   - `cloudmetrics.exe` computes statistical elevation, percentile, canopy cover, canopy relief ratio, and intensity metrics for point cloud files or plot boundaries.
   - `canopymodel.exe` interpolates point clouds to create Canopy Height Models (CHM) saved as GeoTIFF rasters with optional DEM height normalization.
   - `canopymaxima.exe` detects individual tree tops on CHM rasters using Variable Window Local Maxima (VLM) filtering with height-dependent window sizes.
   - `treeseg.exe` performs watershed region-growing individual tree crown segmentation on CHM rasters and outputs crown segment rasters and tabular crown metrics.
   - `groundfilter.exe` filters ground returns from point cloud files and generates a bare-earth ground Digital Elevation Model (DEM) GeoTIFF raster.
   - `clipdata.exe` clips point cloud data by spatial bounding box extents, height thresholds above ground, or elevation ranges.
   - `filterdata.exe` filters point clouds by elevation ranges, return numbers (e.g. first returns), classification, scan angles, or specific point attributes.
   - `thindata.exe` thins and decimates point cloud data by spatially sub-sampling points within a user-defined grid cell size.
   - `returndensity.exe` calculates point density (points per unit area) and return type ratio rasters (e.g., proportion of ground or first returns) saved as GeoTIFFs.
   - `qareport.exe` compares pulse density, ground returns, and flightlines per cell with an acquisition target.
   - `flightlines.exe` writes the center line and extent of each flightline to a GeoPackage.
   - `intensityimage.exe` makes a fine raster of mean return intensity.
   - `topometrics.exe` computes terrain products from ground elevation rasters: slope, aspect, curvatures, solar radiation index, ruggedness, topographic position, and mean elevation, at the raster's own resolution or averaged to larger cells.
   - `canopystats.exe` summarizes a canopy surface raster in larger cells: maximum, mean, standard deviation, and rumple.
   - `topometrics`, `canopystats`, and `gridsurfacestats` convert a raster in another coordinate system or height unit with `/outcrs`.
   - `catalog.exe` scans point cloud directories to produce summary reports of point counts, acquisition extents, and spatial density rasters.
   - `pipeline.exe` chains any combination of the tools above per tile (e.g. ground filter -> canopy model -> tree tops) across a tiled, buffered, multithreaded batch run -- see below and the manual's "Processing many tiles" chapter.
5. **Multi-Tool Batch Pipeline (`pipeline.exe`)**:
   - Configurable tiling engine with spatial buffer management, shared with `gridmetrics.exe`'s own batch/tiled mode.
   - Chains multiple tools per tile as child processes (e.g. `groundfilter,canopymodel,canopymaxima`), auto-wiring a `groundfilter` stage's DEM into any later stage's `/ground` option.
   - Interim per-tile products (and the run's resumable state) live in an `_processing/` subfolder under the output directory.
   - A CSV state tracking file (`pipeline_state.csv`) records each tile and stage's status, so re-runs skip finished work and `/retryfailed`/`/tiles:` can target a subset of tiles.
   - Per-stage finalization: raster stages are mosaicked into a `.vrt` (optionally merged into one GeoTIFF), table stages are concatenated across tiles. `gridmetrics.exe`'s own internal batch/tiled mode does the same concatenation independently for its own per-tile `/output-table` output, without going through `pipeline.exe` at all.

## Project Structure & Executable Suite

```
FUSION2/
├── CMakeLists.txt              # CMake build configuration
├── build.ps1                   # Build both programs into one folder and one zip (and optionally publish)
├── vcpkg.json                  # C++ dependencies (GDAL, LASlib, LASzip)
├── include/
│   └── fusion/
│       ├── raster/GDALRaster.h
│       ├── lidar/LASPointCloud.h
│       ├── cli/ArgumentParser.h
│       ├── table/TableWriter.h
│       └── batch/
│           ├── BatchPipeline.h
│           └── StatusMessenger.h
├── src/
│   ├── libfusion_core/         # Core engine implementation
│   └── tools/                  # Complete CLI executable suite (19 tools)
│       ├── gridmetrics/        # Gridded canopy metrics calculator (single-file + batch/tiled modes)
│       ├── clipdata/           # Point cloud subsetting & spatial clipper
│       ├── groundfilter/       # Ground point filter & DEM creator
│       ├── canopymodel/        # Canopy Height Model (CHM) interpolator
│       ├── catalog/            # Point cloud summarizer & GIS coverage creator
│       ├── canopymaxima/       # Variable Window Local Maxima (VLM) tree top detector
│       ├── treeseg/            # Watershed crown segmentation & tree clipper
│       ├── cloudmetrics/       # Plot & clip point cloud metrics calculator
│       ├── topometrics/        # Terrain products (slope, aspect, curvature, solar index, position)
│       ├── canopystats/        # Canopy surface summaries in larger cells
│       ├── filterdata/         # Point cloud elevation & attribute filter
│       ├── thindata/           # Spatial point cloud decimation & thinning
│       ├── returndensity/      # Point pulse density & return ratio mapper
│       ├── qareport/           # Acquisition quality rasters & summary
│       ├── flightlines/        # Flightline center lines & extents
│       ├── intensityimage/     # Fine mean intensity raster
│       ├── densitymetrics/     # Return density by height layer
│       ├── gridsurfacestats/   # Surface area ratio, roughness & cut/fill volume
│       └── pipeline/           # Multi-tool batch pipeline orchestrator
├── lazuli/                     # Lazuli: its own CMake project, built with Visual Studio
│   ├── CMakeLists.txt, *.cmake
│   ├── build_scripts/          # build.ps1 here only compiles; the one above packages
│   ├── src/                    # Interface, processing code, and unit tests (src/test/)
│   └── docs/                   # Tutorial and notes
└── tests/                      # Evaluation suite, Quarto reports & comparative benchmarks
    ├── run_all_tests.ps1       # Builds and runs the unit tests of both programs
    ├── cpp/                    # Unit tests of the FUSION2 tools
    ├── R/                      # Quarto benchmark report (.qmd)
    └── docs/                   # Rendered HTML evaluation report
```

## Building from Source

### Prerequisites
- **C++17 Compiler**: Visual Studio 2022 (MSVC), GCC 10+, or Clang 12+
- **CMake**: Version 3.20 or higher
- **Dependencies**: GDAL and LASlib / LASzip (can be managed automatically via `vcpkg` or system package manager)

---

### What each program needs

| Program | Compiler | Libraries |
|---|---|---|
| FUSION2 tools | C++17, MinGW from Rtools | Minimal GDAL and LASzip in `deps/`, built on the first run |
| Lazuli | C++20, Visual Studio 2022 with the "Desktop development with C++" workload | vcpkg, triplet `x64-windows-static` |

The two stay separate CMake projects with separate compilers; `build.ps1` runs one after the other. To set up a computer for Lazuli, get the file dialog library and the vcpkg libraries (this can take several hours):

```powershell
git submodule update --init lazuli/src/nativefiledialog-extended
C:\vcpkg\vcpkg.exe install boost gdal proj libgeotiff xtl glfw3 libharu mimalloc --triplet x64-windows-static --classic
```

If Visual Studio, vcpkg, or one of these libraries is missing, `build.ps1` builds the FUSION2 tools, leaves Lazuli out, and says what is missing. An error while compiling Lazuli stops the build.

---

### Toolchains for the FUSION2 tools: MinGW (standard) and MSVC (optional)

The standard build uses the MinGW/Rtools compiler with the minimal static GDAL and LASzip in `deps/`, which `build.ps1` builds on the first run. Each exe needs only DLLs that ship with Windows. The optional MSVC build (`-Toolchain msvc`) uses Microsoft's C++ compiler with static GDAL, PROJ, and LASzip from vcpkg (triplet `x64-windows-static`). On a NAIP3D DSM tile in DEFLATE, ZSTD, and LERC forms, `gridmetrics` from the two builds gave identical output and the same run time. Both builds run on the CPU only. An earlier CUDA GPU path for `canopymodel` and `gridmetrics` is kept on the `gpu-cuda` branch; on the NAIP3D and NAIP-CHM benchmarks it was no faster than the CPU path, and many files run in parallel on the CPU outpace one shared GPU.

`.\build.ps1` builds with MinGW in `build/`. `.\build.ps1 -Toolchain msvc` builds with MSVC in `build_msvc/`, and stops with a list of what is missing if Visual Studio, CMake, or vcpkg is not installed.

Each bundle carries a `build_info.txt` with the version, compiler, and source commit of both programs. Every new build is also copied to Box at `coding\FUSION\FUSION2_releases\v<version>\` (`-BoxReleaseRoot` changes the folder, `-SkipBoxCopy` skips the copy).

Setting up the optional MSVC build on a new computer:
1. Install Visual Studio 2022 with the "Desktop development with C++" workload.
2. Install vcpkg (for example in `C:\vcpkg`) and set `VCPKG_ROOT` to that folder. `build.ps1` installs `gdal[core]` and `laszip` for `x64-windows-static` on its first run, which takes about 15 minutes.

---

### Build Profiles: Minimal (Default) vs Full GDAL

These profiles apply to the MinGW build. The MSVC build takes GDAL from vcpkg instead.

FUSION2 provides two build configurations:

1. **Minimal Standalone Profile (Default - Recommended for Distribution)**:
   - Built against a tailored, minimal static GDAL with only essential remote sensing formats: **GeoTIFF**, **Cloud Optimized GeoTIFF (COG)**, and **VRT (Virtual Raster)**.
   - Enables internal Deflate and LERC compression (ideal for floating-point Canopy Height Models and DEMs).
   - Links static PROJ + SQLite3 for complete EPSG and coordinate reference system support. (This is GDAL/PROJ's own internal SQLite3, used only for its EPSG database -- unrelated to the separate SQLite amalgamation vendored directly under `deps/sqlite3_amalgamation/`, which backs `/output-table`'s `.sqlite` output and isn't part of the GDAL build at all.)
   - Omits heavy, unneeded dependencies (OpenBLAS, Poppler, MySQL, PostgreSQL, NetCDF, HDF5).
   - Produces compact, self-contained executables (about 26 MB each) with **zero external DLL dependencies**.
   - Builds automatically when running `.\build.ps1` (or via `.\build_gdal_minimal.ps1`).

2. **Full / Extended Multi-Format Profile**:
   - Links a complete system or Rtools static GDAL installation with all 150+ raster/vector formats enabled (HDF5, NetCDF, PostGIS, etc.).
   - Useful for specialized workflows requiring non-TIFF scientific raster formats.
   - Produces larger standalone binaries (~108 MB stripped).
   - Enabled by passing `.\build.ps1 -FullGDAL` or passing `-DGDAL_DIR=<path-to-full-gdal>` to CMake.

---

### Quick Build (`build.ps1`)

From inside the `FUSION2` directory, in PowerShell:

```powershell
.\build.ps1
```

This picks the toolchain (see "Toolchains" above), makes sure its static libraries are ready (vcpkg's GDAL and LASzip for MSVC, or the minimal GDAL for MinGW, building them if not already present), configures CMake in Release mode, compiles every tool and the unit tests, runs the unit tests (stopping if any fail), builds Lazuli, collects all the `.exe` files into `bin/`, renders the user manual, and zips them into a versioned bundle at `dist/FUSION2_tools_v<version>-<timestamp>.zip`. If `dist/` already holds a bundle from a previous run, that older zip is moved into `archive/` first.

Useful options:
- `.\build.ps1` -- standard build: MinGW/Rtools.
- `.\build.ps1 -Toolchain msvc` -- the MSVC build; stops with a list of what is missing.
- `.\build.ps1 -Toolchain mingw` -- the MinGW/Rtools build (the same as the default).
- `.\build.ps1 -FullGDAL` -- MinGW only: build using full multi-format static GDAL (NetCDF, HDF, etc.).
- `.\build.ps1 -GDALDir "C:\path\to\cmake\gdal"` -- MinGW only: use a custom user-provided GDAL CMake directory.
- `.\build.ps1 -VcpkgRoot "C:\path\to\vcpkg"` -- vcpkg folder (default: `VCPKG_ROOT`, then `C:\vcpkg`).
- `.\build.ps1 -SkipLazuli` -- the FUSION2 tools only.
- `.\build.ps1 -Jobs 12` -- compile at most 12 files at once (default: one per processor thread).
- `.\build.ps1 -LocalRoot "D:\FUSION2_build"` -- where all output goes (default: `%LOCALAPPDATA%\FUSION2_build`): `build/`, `lazuli/`, `bin/`, `dist/`, and `archive/`. The exes are also copied to the repository's own `bin/`, which git ignores.
- `.\build.ps1 -Reconfigure` -- wipe and re-run CMake configure, for both programs.
- `.\build.ps1 -Publish` -- after building, publish the bundle as a GitHub Release asset via `gh` and delete the previous `tools-v*` release.

The list of tools comes from `CMakeLists.txt`: a program whose source is under `src/tools/` is built, copied, and zipped without any change to `build.ps1`.

### Running the unit tests

```powershell
.\tests\run_all_tests.ps1
```

This builds and runs the unit tests of both programs at the same time, prints a pass or fail summary, and returns a nonzero exit code if any test fails or cannot be built. Lazuli's tests use the `x64-windows` vcpkg libraries (those listed above except `mimalloc`, plus `gtest` and `yaml-cpp`) and `Rscript` on the PATH with the R packages `lidR`, `terra`, and `yaml`, which compute the expected results. `-SkipLazuli` runs the FUSION2 tests alone, and `-Jobs` and `-LocalRoot` work as in `build.ps1`.

### Manual Build of the FUSION2 tools (equivalent CMake commands)

MSVC (standard):

```powershell
C:\vcpkg\vcpkg.exe install "gdal[core]" laszip --triplet x64-windows-static --classic
cmake -S . -B build_msvc -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake `
  -DVCPKG_TARGET_TRIPLET=x64-windows-static -DVCPKG_MANIFEST_MODE=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build build_msvc --config Release --parallel
```

Run `vcpkg install` from the vcpkg folder, or with `--classic` as shown, so it does not use this repository's `vcpkg.json`. `-DCMAKE_BUILD_TYPE=Release` is needed even though Visual Studio builds are multi-config: without it, the vcpkg toolchain finds vcpkg's Debug libraries first.

MinGW (fallback):

1. **Build minimal GDAL (once):**
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\build_gdal_minimal.ps1
   ```

2. **Generate build configuration with CMake pointing to minimal GDAL:**
   ```bash
   cmake -S . -B build -G "Unix Makefiles" -DCMAKE_BUILD_TYPE=Release -DGDAL_DIR=deps/gdal_minimal/lib/cmake/gdal
   ```

3. **Compile all executables in Release mode:**
   ```bash
   cmake --build build --config Release --parallel
   ```

Once compilation finishes, all 19 tool binaries will be available in `build/` (or `bin/` if using `build.ps1`).

---


### Version bumps

The release `<version>` above comes from `VERSION` in `CMakeLists.txt`'s `project()` call -- a manual, single source of truth read by `build.ps1`. Before publishing a release with real functional changes:
1. Bump `VERSION` in `CMakeLists.txt` (semantic versioning: `MAJOR.MINOR.PATCH`).
2. Add a matching `## [<version>] - <date>` entry to [`CHANGELOG.md`](CHANGELOG.md) describing what changed.

`build.ps1 -Publish` checks this automatically before compiling: if the current version was already published, it warns and asks for confirmation before continuing; if `CHANGELOG.md` has no entry for the current version, it warns but does not block.

