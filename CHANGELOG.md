# Changelog

Upgrades and changes to lazuli, newest first. Small bug fixes are left out.

The project forked from Jonathan Kane's Lapis (https://github.com/jontkane/Lapis) at upstream commit `2611b7f`. Version 0.8 was the last upstream release.

## Unreleased

- **Earlier RumpleCSM values are wrong, in every version up to 1.0.** The formula used a constant that did not depend on the cell size, so a level canopy gave 1.41 divided by the cell size (0.47 at 3 ft cells) instead of 1. A level canopy now gives exactly 1, and a tilted plane gives 1 / cos(slope), at every cell size. The error also depends on the heights, so old values cannot be corrected by a factor; compute RumpleCSM again.

## Version 1.0 (December 2026)

- A FUSION2 Pipeline tab sets up, starts, watches, stops, and resumes FUSION2 `pipeline.exe` runs, with a progress map and lists of failed tiles and damaged input files. See `docs/fusion2_pipelines.md`.
- Canopy heights are held in per-file batches instead of one growing list per cell. Output is unchanged, peak memory on a 31-file, 205 GB block fell from 63.7 to 58.8 GB, and full speed no longer depends on the mimalloc memory manager.
- Cells are no longer left as NoData when one of the files covering them has no usable points or cannot be read. Earlier versions, including all 0.9 builds, skipped every cell such a file had in common with its neighbors, in the point metrics and the spectral band metrics. Runs whose `processingLog.txt` says "No points passed filters" may have such gaps.
- The tool is renamed from Lapis to Lazuli, and version numbering starts again at 1.0. Build IDs now read `1.0.<date>_<time>`. The 0.x numbers belong to the Lapis fork history below.
- Point data are read from disk in 4 MB requests instead of about 4 KB, for faster reading from network shares, USB disks, and hard-disk arrays. Output is unchanged.

## December 2026 (builds 0.9.20261210 to 0.9.20261214, before the rename)

- Releases ship as one statically linked executable with the coordinate system database built in.
- Faster multi-threaded runs through the mimalloc memory manager, on by default. On a 31-file, 200 GB test block about 30 cores stayed busy, where the stock Windows heap fell to about 8.
- Raster input: a folder of raster tiles, such as a canopy height model, can replace LAS files. Point metrics, the canopy model, and tree tops are computed from the pixels.
- FUSION2-style point metrics: height, cover and counts, intensity, and strata groups, one multiband GeoTIFF per group, using FUSION2's names. Height statistics match FUSION2 0.0.6 to within 6e-8.
- Better handling of compound coordinate systems and of inputs with different vertical units.

## July 2026

- Acquisition quality report (pulse density, ground returns, flightlines, summary table, PDF chapter) and a flightline vector layer.
- Tiled metric rasters, so large projects no longer need a full-extent raster in memory.
- Vertical units set separately from horizontal units, including feet output and foot-friendly defaults.
- Coordinate system checks: area of use, consistency between files, authority codes, and the output system.
- Area-of-interest polygon mask.
- VRT files for tiled raster outputs.
- Diagnostic GeoPackage recording each run, file, and tile.
- GUI additions: tile progress map, spatial map tab, session restore, and file pickers that remember their last folder.
- Faster runs: parallel file scanning, reprojection, and topography metrics, less lock waiting while point metrics accumulate, a file and tile overlap index, a canopy model cache, and batched raster writes.
- More robust LAZ reading, so one damaged file or tile no longer stops a run.
- Final metadata PDF with a run-failures summary, and `--ini-file=` overriding the last session's settings.
- Builds against GDAL 3.12.

Planned work is listed in `readme.md`.
