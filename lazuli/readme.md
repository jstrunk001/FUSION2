# Download Lazuli for Windows

<img src="docs/images/lazuli_icon.png" alt="Lazuli icon" width="160" align="right">

Download the newest `Lazuli_v<build>_Release.zip` from the Releases page of this repository: https://github.com/jstrunk001/lazuli/releases. The three newest releases are kept in this tools releases folder. The zip holds one file, `Lazuli.exe`, which needs no installer.

- **GUI.** Double-click `Lazuli.exe`, or run `Lazuli.exe --gui` from a console.
- **Command line.** Run `Lazuli.exe` from a console with options. Run with no options, it prints the option list and exits. `--ini-file=<file>` loads saved settings, and `--version` prints the build ID.

**Tutorial.** A step-by-step tutorial with screenshots of the GUI, the command line, the progress screen, the outputs, and the metadata PDF is in [`docs/tutorial`](docs/tutorial/README.md). A single-page version, `docs/tutorial/index.html`, opens in a web browser after the repository is downloaded.

On first run, the executable unpacks its coordinate system database and GDAL data into `%LOCALAPPDATA%\Lazuli\runtime`.

# Known issues

- Large projects can run out of memory, and Lazuli crashes when that happens. Memory use grows with the number of threads and the size of each LAS file. A 31-file, 200 GB block reached about 39 GB after 12 minutes at 31 threads.
- Debug runs (`--debug-run`) read every LAS header before the debug file filter applies, which is slow on large network folders. Scanning headers in parallel is faster.
- All files in a run must share one vertical unit. Lazuli scales Z by the first file's unit, so a folder that mixes feet and meters gives wrong heights. Setting the DEM units to "Same as LAS files" fails with an error when the units differ. This is most obvious when similar projections are used in large projects over large areas, like the recent multi-year USGS releases in northern California. 
- A run that fails cannot be resumed. It starts over.

# About Lazuli

Lazuli is first and foremost designed to b a user-friendly(!!) tool for processing remotely sensed forest structure like lidar point clouds, digital aerial photogrammetry (DAP) point clouds, and predicted-height rasters. The goal is to make processing intuitive and user-friendly, provide on-the-fly projection support, and automajically (and customizably) handle large projects with efficient multi-threaded processing. Lazuli provides a robust suite of opt-in products like 20 m raster metrics, canopy surfaces and derivatives, and individual treed objects and metrics. 

Lazuli has checks on projections, a map-based progress screen, input of height and elevation rasters, and point metrics that match the output of the command-line tools in FUSION2 (https://github.com/jstrunk001/FUSION2) so the two programs give directly comparable results.

This repository (lazuli) is derived from and inspired by Jonathan Kane's user friendly processing tool Lapis (https://github.com/jontkane/Lapis). 
Lazuli has checks on projections, a map-based progress screen, input of height and elevation rasters, and point metrics that match the output of the command-line tools in FUSION2 (https://github.com/jstrunk001/FUSION2) so the two programs give directly comparable results.

This repository (lazuli) is derived from and inspired by Jonathan Kane's user friendly processing tool Lapis (https://github.com/jontkane/Lapis). 

# Current Status

This is the first release of Lazuli, version 1.0. The latest build is on the Releases page. It has been run on production blocks of NAIP-DAP (https://doi.org/10.1016/j.rse.2019.111535), NAIP-CHM (https://github.com/smorf-ntsg/naip-chm), and lidar point clouds in Washington, Oregon, and California. Bugs that crash the program or give wrong output remain, and the program is not feature-complete. Windows is the only supported platform.

## What Lazuli produces

- **Canopy surface model (CSM)** from the highest point in each cell, with optional smoothing and gap filling.
- **Topographic metrics** from the ground model: slope, aspect, curvature, plan curvature, profile curvature, mean elevation, solar radiation index, topographic position index, and topographic ruggedness index.
- **Point metrics** in four groups modeled on FUSION2's gridmetrics: height (`ht_metrics.tif`), cover and counts (`cover_metrics.tif`), intensity (`int_metrics.tif`), and height strata (`strata_metrics.tif`). Each group is one multiband GeoTIFF under `PointMetrics/`, and each group can be switched off (`skip-height-metrics`, `skip-cover-metrics`, `skip-intensity-metrics`, `skip-strata`). Metrics are written for all returns and, unless skipped, for first returns only. The height statistics are ported from FUSION2 (commit `6b40f8a`) and agreed with FUSION2 0.0.6 to within 6e-8 on two test tiles when last compared.
- **Intensity and spectral metrics** for intensity, red, green, blue, and near-infrared: mean, standard deviation, and percentiles from the 5th to the 99th.
- **Tree detection and segmentation.** Tree tops are the local maxima of the canopy surface model (high points). Crowns are segmented by a watershed algorithm or by the method used in FUSION.
- **Acquisition quality report.** `PulseDensity_10m.tif`, `GroundReturns_<cell size>.tif`, `Flightlines_10m.tif`, the summary table `qa_summary.csv`, and a section in the PDF report.
- **Flightline vectors.** `flightlines.gpkg` has a `centerlines` layer and an `extents` layer, one feature for each point source ID.
- **Diagnostic GeoPackage.** `lazuli_diagnostics.gpkg` records the run settings and, for each LAS file, its extent, coordinate system, status, point counts, start time, and end time.
- **Run documentation.** A `Lazuli_Metadata.pdf` report, and `.ini` files holding every setting used, so a run can be repeated.
- **VRT files** that mosaic the tiled outputs of point metrics, band metrics, and topographic metrics.

## Recent added features

- **Raster input.** `raster-input=` takes a folder of raster tiles, such as a canopy height model, in place of LAS files. Each pixel that is not NoData becomes one first return at the pixel center, with the pixel value as its height and an intensity of 0. Point metrics, the canopy surface model, and tree tops are computed from those returns, and the canopy surface model grid defaults to the input raster's grid. A run reads either LAS files or rasters, not both.
- **Vertical units set apart from horizontal units** (`vert-unit`, `user-units`), including feet to meters, for inputs in 3D compound and 2D projected coordinate systems. One vertical unit per run (see Known issues).
- **Coordinate system checks.** Lazuli reports files with missing or mismatched coordinate systems, checks the output coordinate system against its area of use, and reprojects points and DEMs that are in a different coordinate system.
- **Area-of-interest mask** (`aoi-vector` and related options) to limit a run to a vector polygon.
- **Tiled GeoTIFF outputs**, so a large project does not need a full-extent raster in memory.
- **Faster point metrics.** Metrics are finalized from each thread's own buffer, topographic metrics run on several threads, file headers are scanned in parallel, and points are reprojected with a separate PROJ context in each thread. The static build uses mimalloc, a per-thread memory manager, by default. In a 12-minute test on a 31-file, 200 GB block, about 30 cores stayed busy with mimalloc, where the stock Windows heap fell to about 8.
- **More tolerant LAZ reading.** A damaged chunk table or a decompression fault in one file is reported instead of ending the run.
- **GUI additions.** A tile progress map, a map tab, settings from the last session reloaded at startup (`lazulirecent.ini`), file pickers that remember their last folder, and settings tabs that stay visible but disabled while a run is in progress.
- **Single executable.** The static build carries the coordinate system database and GDAL data inside the exe.

## Planned work

- Replace the per-cell height lists with flat per-file buffers, to remove the many small memory allocations made while reading a file.
- Let one large LAS file be read by several threads, and skip the point pass when no product needs points.
- Resume a run after a failure.
- Handle input folders that mix vertical units.
- Port selected upstream Lapis changes made after the fork.
- Additional tree-detection and segmentation algorithms.
- Greater convergence / synergy with fusion2.
- Long term I envision blending lazuli with fusion2 with identical internals, where lazuli is the user-friendly GUI tool that manages / monitors processing
 
Changes by release are in `CHANGELOG.md`, and further documentation is in `docs/`. Open problems and requests are tracked in the GitHub issues.

# Updates and Bug Reports

Report bugs and request features in the GitHub issues of this repository (https://github.com/jstrunk001/lazuli/issues). To hear about new releases, watch the repository.

# Building Lazuli

Lazuli is developed on Windows and tested only there, using vcpkg as the dependency manager. Contributions that make it easier to build on other systems are welcome. The steps below assume familiarity with the command line and with git, but no C++ experience.

1. Install Visual Studio and select the C/C++ development workload (https://visualstudio.microsoft.com/).
2. Install git.
3. Install vcpkg (https://vcpkg.io/en/getting-started.html) and follow its instructions.
4. Install the dependencies. This may take several hours:
   `vcpkg install --clean-after-build --triplet=x64-windows boost gdal proj libgeotiff xtl gtest glfw3 libharu`
   The unit tests also need `yaml-cpp`.
   For the static single-executable build, use the matching `x64-windows-static` triplet and also install `mimalloc:x64-windows-static`.
5. Clone the repository with its submodules:
   `git clone https://github.com/jstrunk001/lazuli.git --recurse-submodules`
6. Run the build script from the repository folder:
   `powershell -ExecutionPolicy Bypass -File build_scripts/build.ps1`
   It finds MSBuild, cmake, and vcpkg (set `VCPKG_ROOT` to your vcpkg folder, or `LAZULI_VCPKG` to override it), builds outside the repository folder, stamps the build ID into `src/build_stamp.hpp`, copies the runtime files next to the executable, and checks that `--version` reports the new build. Add `-Reconfigure` after adding source files, because CMake collects source files when it configures.
7. To update, run `git pull` and then the build script again.
8. To publish a release (maintainers), run `build_scripts/build.ps1 -Static -Release`. It builds the static single executable, zips it, commits the build stamp, creates a GitHub release with the `gh` command-line tool, and deletes all but the newest three releases. This path has not yet been run end to end.

For people familiar with C++, the equivalent manual steps are:

- Clone with `--recurse-submodules`.
- Install the dependencies listed above with vcpkg.
- Configure with `cmake .. -DCMAKE_TOOLCHAIN_FILE=vcpkg\scripts\buildsystems\vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows`.
- Make sure `proj.ini` and `proj.db` (both in the vcpkg folder) end up beside the executable. A static build embeds them. `copyprojandcmake.bat` does the copy and the cmake call for a dynamic build (set `VCPKG_ROOT` first).
- Build the `Release` or `RelWithDebInfo` configuration. The build needs CMake 3.24 or newer, uses C++20, and compiles with MSVC warning level `/W3 /WX`, so a warning stops the build.
- Mimalloc is on by default when it is installed for the triplet; pass `-DLAZULI_USE_MIMALLOC=OFF` to use the stock heap.

Unit tests build when `LAZULI_SKIP_TESTS=OFF`.

# License

Lazuli is released under the BSD 3-Clause License. See `LICENSE.txt`[https://github.com/jstrunk001/lazuli/blob/main/LICENSE.txt].
