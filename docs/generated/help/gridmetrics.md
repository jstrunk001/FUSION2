```text
Usage: gridmetrics <input.las/laz/raster or directory> [optional raster ground path] [other /options]
Computes comprehensive canopy elevation and intensity metrics grid from point clouds

Options:
  /vrt	Batch/tiled mode: generate a GDAL Virtual Raster (.vrt) across tile rasters (on by default)
  /strictinput	Stop at once with exit code 1 when an input point file is damaged or cannot be read. Without it the run continues with the points that can be read, names the files, and ends with exit code 2
  /noautoz	Do not convert heights between height units (feet to meters, for example) when points are converted to /outcrs or a /ground raster is in another unit than the points; /zmult and /zshift still apply
  /merge	Batch/tiled mode: merge the VRT into a single global GeoTIFF file
  /first	Use only first returns for metric calculations
  /rgbstrata	With /rgb and /strata both set, also append a mean/stddev/min/max band set (and matching CSV columns) per selected spectral channel within each height-stratum bucket (<channel>_stratum_NN_*).
  /nointensity	Skip computing intensity metrics
  /all	Use all returns for canopy cover and metric calculations
  /surfstats	Compute surface_area_ratio and roughness bands from the per-cell elevation grid (see /surfstats-source)
  /cog	Write the GeoTIFF rasters (single, tile, and merged) as cloud-optimized GeoTIFFs, which add overviews for fast display and partial reading from cloud storage
  /strataraster	With /strata or /intstrata, also append per-stratum bands (density_stratum_NN, stratum_NN_count/proportion/mean/stddev/min/max, intstratum_NN_...) to the multiband output, in single-file and batch mode
  /nodata-as-zero	Raster input only: count missing-data pixels (NaN or the raster's NoData value) as zero-height returns instead of skipping them -- for canopy height models where missing pixels are bare ground, so cover and density include them
  /exp	Compute additional experimental metrics from RSForTools
  /zexact	Keep heights unrounded for the ht_* metrics. By default each height is set to the middle of its 2 cm (meters) or 1/16 ft (feet) step first, which moves no height by more than 1 cm, leaves ht_mode unchanged, and makes the metrics faster to compute
  /noraster	Skip writing the GeoTIFF raster(s) -- only valid together with /output-table, since a run must produce at least one output
  /profile	Report high-resolution wall-clock timing breakdown across decompression, binning, metric computation, and I/O
  /maxmem:<value>	Batch/tiled mode: maximum output-grid memory in GB for file-parallel mode before falling back to tiled mode (0 = unlimited) (default: 32)
  /threads:<value>	Number of worker threads. Batch/tiled mode: input files (or tiles) processed at once. A single raster input: threads sharing the raster's pixels (and GDAL's decompression, unless GDAL_NUM_THREADS is set); the output does not depend on the thread count (default: 4)
  /zshift_ground:<value>	Add this offset to /ground raster elevation values after /zmult_ground, before subtracting from point Z (default: 0.0)
  /outlier:<value>	Trim elevation outliers outside min,max values in output vertical units (e.g. -5,150) (default: )
  /zmult_ground:<value>	Multiply /ground raster elevation values by this factor before subtracting from point Z (e.g. 3.28084 for meters to feet) (default: 1.0)
  /minht:<value>	Minimum height above ground for canopy metrics calculation (in output vertical units, after /zmult and /zshift) (default: 2.0)
  /incrs:<value>	Coordinate system to assume for every input file (point clouds and rasters) instead of the one each file declares (same forms as /outcrs). Also gives one to files that declare none (default: )
  /nodata:<value>	Value for cells with zero returns at all: NA, or a number such as 0, -9999, or inf (default: NA)
  /voxelsize:<value>	3D voxel resolution for voxel volume metrics (same units as the input) (default: 20.0)
  /outcrs:<value>	Coordinate system of the output: an EPSG code such as EPSG:32610, WKT, a .prj file, or a raster/LAS file whose CRS to use. Points (and a ground raster in another CRS) are converted to it while processing. Without it nothing is converted (default: )
  /return:<value>	Return numbers to keep: /return:1 or /return:1,2 for an explicit list (ranges like /return:1-2 also work), or the mnemonics /return:first, /return:last, /return:only, /return:intermediate. Omit to keep every return. (default: )
  /ground:<value>	Path to ground surface DEM raster (GeoTIFF, ENVI, IMG), or a directory of DTM tiles to mosaic on the fly (default: )
  /gridorigin:<value>	Anchor point X,Y for cell edges so neighboring tiles line up on one grid (cell edges fall at X + k*cellsize and Y + m*cellsize) (default: )
  /zshift:<value>	Add this offset to final elevation/height values after /zmult; height/elevation thresholds apply after this transform (default: 0.0)
  /class:<value>	Point classifications to keep. Omit for the default (excludes ASPRS noise classes 7 and 18); /class:all or /class:* keeps every class; /class:2,3,4,5 or /class:1-5 whitelists the listed classes; /class:~7,9,18 blacklists them (keeps every other class). (default: )
  /buffer:<value>	Batch/tiled mode: tile buffer distance (default: 50)
  /zmult:<value>	Multiply final elevation/height values by this factor (e.g. 0.3048 for feet to meters); height/elevation thresholds apply after this transform (default: 1.0)
  /extent:<value>	Project extent LLX,LLY,URX,URY, in the coordinate system the inputs are read in (the /outcrs system, or the one most input files declare). Batch/tiled mode default: the extent of the input files, snapped to the cell size; single-file mode fixes the output grid origin at (LLX, URY) (default: )
  /heightcut:<value>	Height cutoff threshold for canopy cover calculations (defaults to minht; in output vertical units) (default: )
  /noheight:<value>	Value for height-dependent bands (ht_*, int_*) when a cell has returns but none clear the height cutoff: NA, or a number such as 0, -9999, or inf (default: 0)
  /cellsize:<value>	Output grid cell size in project units (default: 10.0)
  /zunits:<value>	Units of the output heights for rounding: m or ft. Default: the linear unit of the input's CRS. Needed when heights are not in that unit (for example NAIP-CHM centimeters converted with /zmult:0.01 are meters) (default: )
  /dtmcrs:<value>	Coordinate system to assume for the /ground elevation raster (the DTM) instead of the one it declares (same forms as /outcrs) (default: )
  /strata:<value>	Comma-separated height strata thresholds (e.g. 0.5,2.0,5.0,10.0,20.0) (default: )
  /intstrata:<value>	Comma-separated intensity strata height thresholds (default: )
  /tilesize:<value>	Batch/tiled mode: tile width,height in project units (default: 1000,1000)
  /rgb:<value>	Comma-separated spectral channels to compute a statistic bundle for: R, G, B, N, or all (every channel the input file's LAS point format actually carries) (default: )
  /surfstats-source:<value>	Elevation source for /surfstats: max (typical CHM top-surface use) or mean (ground-DTM-style runs) (default: max)
  /outroot:<value>	Base root name for output CSV summary metrics tables (default: )
  /outdir:<value>	Output directory for rasters and CSV reports (also the batch/tiled mode output directory) (default: .)
  /output-mode:<value>	Output raster mode: multiband or singleband (default: multiband)
  /output-table:<value>	Write the full per-cell metrics table alongside the raster (path ending in .csv or .sqlite) -- omit to skip table output entirely (default: )
```
