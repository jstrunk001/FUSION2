# Plan: one program suite with the Lazuli interface and all Lazuli outputs in FUSION2

2026-12-31. Extends `national_scale_plan.md`. Branch: `feature/unified-lazuli`.

## 1. Goal

- Lazuli's source sits in `lazuli/` in this repository, and `Lazuli.exe` is built into the same folder as the FUSION2 tools.
- FUSION2 command-line tools can produce every output Lazuli produces.
- Every tool that reads spatial data can read inputs in different coordinate systems and write in a chosen one.
- The interface runs the FUSION2 tools. Lazuli's own engine stays until FUSION2's outputs are shown to match, and serves as the reference for the comparison.

**Publication.** This repository is public and the Lazuli repository is private. Branches that hold Lazuli code stay on the local computer until the owner decides to publish them.

## 2. Outputs to add

| Lazuli output | FUSION2 today | Work |
|---|---|---|
| Curvature, profile and plan curvature, solar radiation index, ruggedness, topographic position, mean elevation | Slope and aspect only | U1: extend `topometrics` |
| Canopy surface summaries: maximum, mean, standard deviation, rumple | None | U1: new tool |
| Pulse density, ground returns, flightline count, summary table | `returndensity`, `catalog` cover part | U2: new tool |
| Flightline center lines and extents | None | U2: new tool |
| Fine-scale mean intensity | None | U2: new tool |
| GeoPackage output | The bundled GDAL has no GeoPackage writer | U2: enable it |
| Near-infrared and other spectral metrics | Partly, through `/rgb` | U2: check and fill gaps |
| Canopy surface gap filling and smoothing choices | Partly | U3 |
| Tree points, crown polygons, crown height raster, both segmentation methods | Table and crown raster, one method | U3 |
| Area-of-interest mask with buffer, holes, invert, clip | Polygons in two tools | U4 |
| First and all returns in one run | Separate runs | U4 |
| Run report (PDF), settings files, diagnostic GeoPackage, tile layout | None | U6 |

## 3. Reprojection

`/outcrs`, `/incrs`, `/dtmcrs`, and `/noautoz` get the same meaning in every tool as in `gridmetrics`.

| Tools | Package |
|---|---|
| `topometrics`, `gridsurfacestats`, new raster tools | U1 |
| New point tools | U2 |
| `canopymaxima`, `treeseg` | U3 |
| `canopymodel`, `groundfilter`, `clipdata`, `filterdata`, `thindata`, `returndensity`, `densitymetrics`, `catalog`, polygon files in `cloudmetrics` and `clipdata` | U4 |
| `pipeline` | F1 (under way) |

Rasters are resampled at most once, before any derived value is computed. Slope, aspect, and curvature are computed after reprojection, never reprojected themselves.

## 4. Order

1. **Now:** U1 terrain and canopy summaries, U2 acquisition products and GeoPackage, U5 one build for both programs.
2. **After the F1, F2, L1, and L2 branches merge:** U3 trees, U4 point-tool reprojection and masks. These edit files F2 is changing.
3. **Last:** U6 connects every product to `pipeline` and the interface, adds the run report, and compares all outputs with Lazuli's.

## 5. Acceptance

- Each ported product matches Lazuli's on the same input and grid. Differences are measured and explained.
- Each tool gives the same result, within a stated tolerance, for a mixed-system folder and for the same data converted beforehand.
- With no coordinate options and one input system, existing outputs do not change.
- All unit tests in both programs pass, and both build from one script.
