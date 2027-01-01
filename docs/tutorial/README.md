# Lazuli tutorial

*This page is also available as a single web page, [index.html](index.html), which can be opened in a browser after downloading the repository.*

This tutorial runs Lazuli on a small test point cloud, first through the graphical interface (GUI) and then from the command line, and walks through everything the run writes. It was made with build `0.9.20261214_123252` on Windows.

## 1. What Lazuli does

Lazuli reads aerial lidar point clouds (`.las` or `.laz`) and a ground elevation model, and writes forestry products on a regular grid:

- a canopy surface model (CSM) and statistics of it;
- point metrics in four groups (height `ht_`, cover and counts, intensity `int_`, and height strata), each a multiband GeoTIFF;
- tree tops and tree segments;
- topographic metrics from the ground model;
- an optional acquisition quality report and flightline vectors;
- a metadata PDF and `.ini` files that record exactly what was done, so a run can be repeated.

Lazuli is in alpha (version 1.0). Windows is the only supported platform. See `readme.md` for the known issues.

## 2. Install

1.  No installer is needed. The release program is linked with the Visual C++ runtime built in, so it does not need `vc_redist.x64.exe`. If Windows reports a missing `VCRUNTIME140.dll` or `MSVCP140.dll` anyway, install the runtime from [vc_redist.x64.exe](https://aka.ms/vs/17/release/vc_redist.x64.exe).

2.  Unzip `dist/Lazuli_v0.9.20261214_123252_Release.zip`. It holds one program, `Lazuli.exe`.

3.  Check the install by opening a terminal in that folder and running:

        Lazuli.exe --version
        Lazuli v0.9.20261214_123252

Running `Lazuli.exe` with no arguments opens the GUI. Running it with options, or with `--ini-file`, runs without the GUI.

## 3. The sample data

The repository carries a small real point cloud for testing, in `src/test/testdata/`:

| File | What it is |
|----|----|
| `real_data.laz` | One point cloud tile, NAD83(2011) / UTM zone 11N with NAVD88 heights in meters (4.5 MB). |
| `real_data_left.tif` | A ground elevation model covering it, NAD83(2011) / UTM zone 11N, meters. |

Copy both files to a working folder such as `C:\lazuli_tutorial\`. The area is about 100 m by 100 m, so a run takes about 12 seconds. The examples below use a 30 m output cell, so the metric rasters have only a few cells; the canopy surface model (1 m cells) and the quality rasters (10 m cells) show more detail.

> Lazuli does not build a ground model from the points. It needs a ground elevation model (a DEM from earlier processing) alongside the point cloud, unless the point heights already measure height above ground.

## 4. The GUI

Start `Lazuli.exe` with no arguments. The window has seven tabs, plus a Progress tab that appears once a run starts. Settings from the last session reload when the program opens, and the file pickers remember their last folder.

### Run tab

![Run tab](images/gui_run.png)

*Figure 1. The Run tab as it first opens. Name the run, choose the output folder, and start the run. Progress and messages fill the two panels below.*

- **Name of Run** (`--name`) is added to the metadata files. **Prepend run name** (`--prepend-name`) also puts it at the start of each output file name.
- **Output Folder** (`--output`) receives everything the run writes.
- **Debug run** limits the run to a small block of tiles (5 by 5 by default; `--debug-n` and `--debug-w`) for a quick test.
- **Start Run** begins processing. **Check Vertical Units** runs the vertical-units diagnostic only (`--check-units`). **Load Parameters** and **Save Parameters** read and write an `.ini` file. **Save Parameters as Default** makes the current settings the starting values. **Reset** returns every setting to its default.

### Map tab

![Map tab](images/gui_map.png)

*Figure 2. The Map tab after pressing Generate Map Preview and zooming in with the mouse wheel. The orange and blue outlines are the ground model file and the point cloud file. Hovering over a tile shows its name and status.*

The check boxes show or hide the processing tiles, the lidar file footprints, and the ground model (DTM) file footprints. Press **Generate Map Preview** after adding files to draw them, and use the mouse wheel to zoom. Use the map to confirm that the point clouds and the ground model overlap before starting a long run. During a run the tiles are colored by status: pending, processing, complete, no data, or failed.

### Las Files tab

![Las Files tab](images/gui_las.png)

*Figure 3. The Las Files tab with the sample point cloud added.*

- Choose **LAS / LAZ Point Clouds** or **Raster Input (CHM / DSM)**. A run reads one kind, not both (`--las` or `--raster-input`).
- **Add Las Files** adds individual files, **Add Las Folder** adds a folder, and **Add subfolders** makes folder searches include subfolders. **Remove All** clears the list. On the command line a folder can also be given with a wildcard such as `C:\data\*.laz`.
- **CRS of Laz Files** and **Vertical units in laz files** default to **Infer from files**. Override them when a file header is missing or wrong.

### Ground Model tab

![Ground Model tab](images/gui_ground.png)

*Figure 4. The Ground Model tab with the sample ground model added.*

Lazuli does not build a ground model from the points. Either choose **Provide pre-made DEM rasters** and add the DEM files (`--dem`), or choose the first option when the point heights already measure height above ground. Heights are then the point elevation minus the ground elevation interpolated from the DEM. The coordinate system and vertical units of the DEM files can be inferred, set, or taken to match the point clouds.

> A run with neither a DEM nor the height-above-ground option stops with `No DEM rasters specified`.

### Processing Options tab

![Processing Options tab](images/gui_processing.png)

*Figure 5. The Processing Options tab holds units, output grid, point filters, and computer settings.*

| Panel | Option | Meaning |
|----|----|----|
| Output Horizontal Units | `--user-units` | Meters, international feet, or US survey feet. |
| Output Vertical Units | `--vert-unit`, `--vert-scale` | Same as horizontal (the default), a named unit, or a custom scale factor k, where the output height is the LAS Z value times k. |
| Output Alignment | `--align`, `--out-crs`, `--cellsize` | The grid of the metric rasters. **Specify From File** copies the grid of an existing raster; **Specify Manually** sets the coordinate system. The default coordinate system is the same as the Las files, and the default cell size is 30 m. |
| Filters | `--minht`, `--maxht`, `--class` | Withheld points are dropped by default. Points below -8 m or above 100 m are dropped, and so are classes 7 (low noise), 9 (water), and 18 (high noise). A maximum scan angle can also be set. |
| Computer-Specific Options | `--thread`, `--no-verbose` | The number of threads (the default is the number of cores) and verbose logging. |

### Product Options tab

![Product Options tab](images/gui_product.png)

*Figure 6. The Product Options tab, showing the Point Metrics sub-tab.*

The top panel switches products on and off: Point Metrics, Canopy Surface Model, Tree ID, Topographic Metrics, and the Fine-Scale Intensity Image. Below it, one sub-tab per product holds that product's settings: Point Metrics, Canopy Surface Model, Tree ID, Topography, QA Report, and Flightlines.

- **Point Metrics**: the canopy cutoff height (`--canopy`, 2 m by default); common or all metrics (`--adv-point`); all returns, first returns, or both; the height, cover, and intensity groups (`--skip-height-metrics`, `--skip-cover-metrics`, `--skip-intensity-metrics`); exact heights (`--exact-heights`); the old metric file names (`--legacy-metric-files`); spectral metrics (`--spectral-metrics`); and the height strata breaks (`--strata`).

![Tree ID sub-tab](images/gui_product_treeid.png)

*Figure 7. The Tree ID sub-tab. The High Points algorithm finds the tree tops, and the watershed or McGaughey algorithm divides the canopy among them.*

![QA Report sub-tab](images/gui_product_qa.png)

*Figure 8. The QA Report sub-tab. The target pulse density and tolerance set the compliance rule (Section 9).*

### Area of Interest tab

![Area of Interest tab](images/gui_aoi.png)

*Figure 9. The Area of Interest tab with the polygon option chosen.*

Process the full area, a rectangular extent, or the area in a polygon. For a polygon, choose the vector file (`--aoi-vector`), a buffer distance (`--aoi-buffer`, 30 m by default), whether to drop interior holes (`--aoi-drop-holes`), whether to process the area outside the polygon (`--aoi-invert`), and whether to clip the finished rasters to the polygon boundary (`--aoi-clip`).

## 5. Starting a run and the progress screen

With the sample files loaded on the Las Files and Ground Model tabs, a name and output folder on the Run tab, and 30 m for the cell size, press **Start Run**. The tabs stay readable during the run, and a Progress tab appears beside Area of Interest.

![Progress during a run](images/gui_progress.png)

*Figure 10. The Run tab during a run. The Progress panel shows each stage and the tile status map; the lower panel collects messages, warnings, and errors.*

![Finished run](images/gui_finished.png)

*Figure 11. The Run tab after the run finishes.*

A run goes through the same stages whether it starts in the GUI or on the command line: identify files, check coordinate systems and vertical units, write the run parameters, prepare each product, build the first metadata PDF, process point files, process tiles, finalize each product, and write the final metadata PDF. **Tile Finished 1/1** means the one processing tile is done. In the Final Processing Status page of the metadata PDF (Figure 22), a complete tile is green.

## 6. The command line

Every GUI setting has a command-line option; `Lazuli.exe --help` lists them all. The run in the previous section is:

    Lazuli.exe ^
      --las C:\lazuli_tutorial\real_data.laz ^
      --dem C:\lazuli_tutorial\real_data_left.tif ^
      -O C:\lazuli_tutorial\run_cli ^
      -N tutorial_demo ^
      --cellsize 30 --csm-cellsize 1 --canopy 2 --thread 8 ^
      --qa-report --flightline-vector --nodefault

`--nodefault` ignores the saved default settings so the run depends only on what is written on the command line.

![Console output](images/cli_console_output.png)

*Figure 12. The text the program prints during the run above (folder paths shortened). It lists the stages in order and ends with `Done!`. The program prints its messages twice in a command-line run; only the first copy is shown.*

### Using an .ini file

All settings can be kept in a settings file, one `name=value` per line. [example_run.ini](example_run.ini) holds the settings of this tutorial:

    Lazuli.exe --ini-file example_run.ini

- An option given on the command line overrides the same option in the file, so the paths in the example can be changed without editing it.
- A flag such as `qa-report` is written with nothing after the equals sign.
- Every run writes the settings it used to `RunParameters/` (Section 7). Any of those files can be loaded with `--ini-file` or the GUI's **Load Parameters** button.
- Passing `--ini-file` turns off the automatic reload of the last GUI session, so a batch run never picks up leftover GUI settings.

## 7. What a run produces

    run_cli/
      CanopySurfaceModel/        CanopySurfaceModel_Col1_Row1_Meters.tif   (1 m cells, one file per tile)
      CanopyMetrics/             Max, Mean, StdDev, and Rumple of the canopy surface model
      PointMetrics/
        AllReturns/              ht_metrics.tif  cover_metrics.tif  int_metrics.tif  strata_metrics.tif
        FirstReturns/            the same four files, first returns only
      Topography/                Slope, Aspect, Curvature, Solar Radiation Index, Topographic Position Index, ...
      TreeApproximateObjects/    Points/ (tree tops), Watershed/ (segment rasters and tree height rasters)
      QualityAssurance/          PulseDensity_10m.tif  Flightlines_10m.tif  qa_summary.csv
      Flightlines/               flightlines.gpkg
      Layout/                    footprints of the LAS files, DEM files, and processing tiles (shapefiles)
      RunParameters/             the .ini files that record the settings
      lazuli_diagnostics.gpkg     status and timing of every input file
      processingLog.txt          the text log of the run
      tutorial_demo_Lazuli_Metadata_FINAL.pdf

### Canopy surface model and tree tops

![Canopy surface model](images/product_csm.png)

*Figure 13. The canopy surface model: the height of the canopy at each 1 m cell.*

![Tree tops](images/product_tree_tops.png)

*Figure 14. The 51 tree tops found by the default high-point algorithm, over the canopy surface model.*

### Point metrics

Each group is one multiband GeoTIFF; the band names say what each band holds. `ht_metrics.tif` has 40 bands (for example `ht_mean`, `ht_p95`, `ht_cv`), `cover_metrics.tif` has 17 (for example `canopy_cover`, `point_density`), `int_metrics.tif` has the same statistics for intensity, and `strata_metrics.tif` has statistics for each height layer. Open a file in QGIS and pick a band, or read it in R with `terra::rast()`. The values follow FUSION2's `gridmetrics`.

![ht_p95](images/product_ht_p95.png)

*Figure 15. The `ht_p95` band of `PointMetrics/AllReturns/ht_metrics.tif`: the 95th percentile height of the returns in each 30 m cell.*

![canopy_cover](images/product_canopy_cover.png)

*Figure 16. The `canopy_cover` band of `cover_metrics.tif`: the percent of returns above the 2 m canopy threshold.*

### Topography

![Mean elevation](images/product_elevation.png)

*Figure 17. `MeanElevation_Meters.tif`, the mean ground elevation in each 30 m cell. On a full-size project the same folder holds slope, aspect, curvature, solar radiation, and topographic position rasters; on this 100 m sample they are written but hold no data. `TopoMetrics.vrt` opens all topographic rasters together in QGIS.*

## 8. The metadata PDF

Each run writes `<name>_Lazuli_Metadata.pdf` when processing starts, and `<name>_Lazuli_Metadata_FINAL.pdf` when it ends. The final one adds the run status pages. Together with the `.ini` files, it documents the run in plain language: what filters were applied, what each output file contains, and which coordinate system and units were used. [The PDF from this tutorial run](example_output/tutorial_demo_Lazuli_Metadata_FINAL.pdf) (21 pages) is included in the repository.

![PDF cover](images/pdf_cover.png)

*Figure 18. Cover page.*

![PDF run parameters](images/pdf_run_parameters.png)

*Figure 19. The RunParameters page describes each `.ini` file.*

![PDF point filters](images/pdf_point_filters.png)

*Figure 20. The Point Filters page lists the height limits, the withheld-point rule, and the rejected classes.*

![PDF point metrics](images/pdf_point_metrics.png)

*Figure 21. The Point Metrics page lists the bands in each metric file.*

![PDF final status](images/pdf_final_status.png)

*Figure 22. Final Processing Status: each processing tile is colored by its result (green is complete).*

![PDF project map](images/pdf_project_map.png)

*Figure 23. Project Map: processing tiles, point cloud files, and ground model files. The red circle marks the project area, which is small on a page-sized map.*

The pages before the maps also cover output coordinate system, ground model, canopy surface model, canopy metrics, tree-approximate objects, topographic metrics, the coordinate system inventory, the vertical-units diagnostic, and a run failure summary.

## 9. The quality report

Add `--qa-report` (the QA Report sub-tab of Product Options) to write three products that check the acquisition against a delivery specification: a pulse density raster, a count of flightlines per cell, and a summary table. The target density and tolerance are set with `--qa-target-pulse-density` and `--qa-pulse-density-tolerance`; `--qa-ground-returns` adds a raster of ground return density.

![Pulse density](images/product_pulse_density.png)

*Figure 24. `PulseDensity_10m.tif`, in pulses per square meter.*

![PDF QA page](images/pdf_quality_assurance.png)

*Figure 25. The Acquisition Quality Assurance page of the metadata PDF. In this run, 36 of 36 interior cells met the 8 pulses per square meter target (with a 1% tolerance).*

Only interior cells (cells whose four neighbors also have pulses) count toward compliance, so partial cells at the edge of the data do not bias the result. [qa_summary.csv](example_output/qa_summary.csv) holds the counts.

## 10. Common problems

| What you see | What to do |
|----|----|
| `No DEM rasters specified` and `Run Failed` | Add a ground model (Ground Model tab, or `--dem`). |
| A warning that the vertical units look wrong, or heights that are 3.28 times too large or small | Run **Check Vertical Units** (`--check-units`). It compares the point elevations with the ground model under each unit. If the file header is wrong, set the units on the Las Files tab or with `--vert-unit`. The result is also printed in the metadata PDF. |
| A coordinate system message | Lazuli reports missing or mismatched coordinate systems and reprojects inputs that differ. Give the correct system on the Las Files tab if a header has none. |
| The program stops on a large project | The risk of running out of memory is higher with under 30 GB of memory or with files that are not tiled. Reduce `--thread`. See the known issues in `readme.md`. |
| Empty cells show huge values in QGIS | This is cosmetic: empty tiles hold the largest floating-point values. See the known issues in `readme.md`. |

Report bugs at [github.com/jstrunk001/lazuli/issues](https://github.com/jstrunk001/lazuli/issues).

## 11. Remake this tutorial

1.  Run the command line example in Section 6 into a folder such as `C:\lazuli_tutorial\run_cli`, saving the console text to a file.

2.  Make the maps, the PDF page pictures, and the console picture:

        Rscript r_scripts/make_tutorial_figures.R C:/lazuli_tutorial/run_cli docs/tutorial/images console.txt

3.  Take the GUI screenshots by dot-sourcing `powershell/gui_capture_tools.ps1` and calling `Set-LazuliWindow`, `Click-Lazuli`, and `Save-LazuliShot`. The computer must be unlocked and showing the desktop.
