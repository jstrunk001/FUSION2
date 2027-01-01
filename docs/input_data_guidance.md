# Input data guidance: coordinate systems and units

What Lazuli does with inputs whose coordinate systems or units differ, and what to check before a run. Each statement below was checked against the source.

## Coordinate systems

- **Point files in different horizontal coordinate systems are reprojected.** Lazuli reads each file's coordinate system from its header, transforms the file's extent to the output coordinate system, and transforms the points when they are read. For every distinct coordinate system that differs from the output one, the log carries a `Cat2C` warning that names the number of files, the system, and its horizontal unit.
- **Ground models (DEMs) in a different coordinate system are reprojected** once per DEM, with bilinear resampling. The log carries a `Cat2D` warning that names both systems and their units. A DEM in different horizontal units from the output (for example meters against US survey feet) is handled the same way.
- **A coordinate system can be supplied** with `las-crs` (and `dem-crs` for ground models) when headers lack one or carry the wrong one. The output system is set with `out-crs`.
- **Read the warnings.** A `Cat2C` line you did not expect usually means a stray file in the input folder.
- **Review each file's declared system after a run** in `lazuli_diagnostics.gpkg`: the `las_files` and `dtm_files` layers have a `native_crs` field.

## Vertical units

- The unit of the point Z values is detected from each file's coordinate system. For a 2D projected system, which leaves the vertical unit unknown, Lazuli takes the horizontal unit as the vertical one (for example US survey feet for EPSG:2927).
- The output vertical unit is set separately from the horizontal unit: same as horizontal, meters, international feet, US survey feet, or a custom scale factor.
- **A run has one vertical input unit.** Lazuli scales Z using the first file's unit. A folder that mixes feet and meters gives wrong heights, and Lazuli does not stop it. The only check is that setting the DEM units to "Same as LAS files" fails when the files differ. Convert the files to one unit first (for example with `las2las` or PDAL), or run them separately.
- Prefer coordinate system definitions that include the vertical component, so PROJ can build a vertical transform.

## Raster input

`raster-input=` takes a folder of rasters instead of LAS files. Each pixel that is not NoData becomes one first return at the pixel center, with the pixel value as its height. A run cannot mix LAS files and raster input. Set the raster's vertical unit if its coordinate system does not carry one.
