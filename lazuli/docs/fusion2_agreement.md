# How Lazuli point metrics match FUSION2 gridmetrics

Lazuli computes the same four metric groups as the FUSION2 `gridmetrics` tool (https://github.com/jstrunk001/FUSION2), so output from the two programs can be compared cell by cell.

## Groups and files

| Group | Output file (under `PointMetrics/`) | Switch off with |
|---|---|---|
| Height | `ht_metrics.tif` | `skip-height-metrics` |
| Cover and counts | `cover_metrics.tif` | `skip-cover-metrics` |
| Intensity | `int_metrics.tif` | `skip-intensity-metrics` |
| Strata | `strata_metrics.tif` | `skip-strata` |

Each file is one multiband GeoTIFF, with band names such as `ht_p95`. The prefix is always `ht_`, whether or not heights were normalized with a ground model. `legacy-metric-files` also writes one file per metric under the older names.

## Definitions that follow FUSION2

- **Height rounding.** By default each height is rounded to the middle of its 2 cm step (1/16 ft step for feet), as FUSION2 does unless `/zexact` is given. `exact-heights` turns the rounding off.
- **Percentiles** are linear interpolation between the two nearest ordered values (R's type 7).
- **Mode** uses 0.5-unit bins and reports the middle of the fullest bin.
- **Moment statistics** divide by n - 1, as FUSION 4.40 does: standard deviation, variance, coefficient of variation, skewness (`sum(d^3) / ((n - 1) SD^3)`), and kurtosis (`sum(d^4) / ((n - 1) SD^4)`, with no subtraction of 3).

## Agreement

The height statistics are ported from FUSION2 (commit `6b40f8a`). The values agreed with FUSION2 0.0.6 to within 6e-8 on two test tiles when last compared, with cells that are NoData in one program also NoData in the other. The comparison script is `R/compare_fusion2_point_metrics.qmd`. Compare on the same grid: FUSION2 anchors a raster-input run's grid to the input raster's upper-left corner, so give Lazuli the same origin.
