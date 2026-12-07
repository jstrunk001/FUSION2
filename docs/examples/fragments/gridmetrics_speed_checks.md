| Check | Result | Observed | Expected |
|:----------------------------------------|:----------|:-------------------------|:-------------------------|
| gridmetrics /​threads:1: exits with status 0 | pass | 0 | 0 |
| gridmetrics /​threads:16: exits with status 0 | pass | 0 | 0 |
| /​threads:1: metrics raster written | pass | naip3d_​dsm_​gridmetrics.tif | naip3d_​dsm_​gridmetrics.tif |
| /​threads:1: metrics table written | pass | threads_​1_​table.csv | threads_​1_​table.csv |
| /​threads:1: same bands as the default run | pass | 57 | 57 |
| /​threads:1: every band identical to the default run (4 threads) | pass | 0 | 0 changed band values |
| /​threads:1: table identical to the default run | pass | identical | identical |
| /​threads:16: metrics raster written | pass | naip3d_​dsm_​gridmetrics.tif | naip3d_​dsm_​gridmetrics.tif |
| /​threads:16: metrics table written | pass | threads_​16_​table.csv | threads_​16_​table.csv |
| /​threads:16: same bands as the default run | pass | 57 | 57 |
| /​threads:16: every band identical to the default run (4 threads) | pass | 0 | 0 changed band values |
| /​threads:16: table identical to the default run | pass | identical | identical |
| gridmetrics on a block of the surface: exits with status 0 | pass | 0 | 0 |
| ground block: metrics table written | pass | ground_​block_​table.csv | ground_​block_​table.csv |
| ground block: reported size matches the rule (W x H of the ground's... | pass | 239 239 500 500 | 239 239 500 500 |
| ground block: fewer ground cells read than the whole raster holds | pass | 57121 | < 250000 |
| ground block: 100 cells,​ all found in the full run's grid | pass | 100 | 100 |
| ground block: every metric equals the full run in the same cells | pass | identical | identical |
| gridmetrics on a ZSTD copy: exits with status 0 | pass | 0 | 0 |
| gridmetrics on a LERC copy: exits with status 0 | pass | 0 | 0 |
| LERC copy: metrics raster written | pass | naip3d_​dsm_​lerc_​gridmetrics.tif | naip3d_​dsm_​lerc_​gridmetrics.tif |
| ZSTD copy: every pixel unchanged | pass | 0 | 0 |
| ZSTD copy: metrics raster written | pass | naip3d_​dsm_​zstd_​gridmetrics.tif | naip3d_​dsm_​zstd_​gridmetrics.tif |
| ZSTD copy: metrics table written | pass | zstd_​table.csv | zstd_​table.csv |
| ZSTD copy: same bands as the default run | pass | 57 | 57 |
| ZSTD copy: every band identical to the default run (4 threads) | pass | 0 | 0 changed band values |
| ZSTD copy: table identical to the default run | pass | identical | identical |
| LERC copy: no pixel moves by more than 1 cm | pass | 0.00999 | <= 0.01 m |
| LERC copy: smaller file than the ZSTD copy | pass | 0.33 | < 0.63 MB |

: Automated checks on the example run of `gridmetrics` threads, part of the ground model, and compressed rasters. {#tbl-checks-gridmetrics-speed}

