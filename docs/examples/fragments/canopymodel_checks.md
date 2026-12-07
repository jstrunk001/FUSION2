| Check | Result | Observed | Expected |
|:----------------------------------------|:----------|:-------------------------|:-------------------------|
| canopymodel: exits with status 0 | pass | 0 | 0 |
| canopymodel /​smooth:3: exits with status 0 | pass | 0 | 0 |
| canopymodel /​slope: exits with status 0 | pass | 0 | 0 |
| canopy height model written | pass | chm.tif | chm.tif |
| CHM: raster sits on the tile's real coordinates | pass | 1023755.00,​ 1023956.00,​  598873.99,​  59907... | 1023755.00,​ 1023954.98,​  598875.00,​  59907... |
| CHM: coordinate system attached | pass | present | present |
| no CHM cell exceeds the tallest point above ground | pass | 0 cells; max 177.83 | 0 cells above 181.06 ft |
| no CHM cell more than 1 ft below ground | pass | -0.17 | >= -1 ft |
| median \|CHM - R reference\| under 0.5 ft (plausible cells) | pass | 0 | < 0.5 ft |
| /​smooth:3 CHM written | pass | chm_​smooth3.tif | chm_​smooth3.tif |
| /​smooth:3 lowers cell-to-cell variance | pass | 1383.46 | < 1599.93 |
| /​slope CHM written | pass | chm_​slope.tif | chm_​slope.tif |
| /​slope changes at least one cell | pass | 2.527 | > 0 |
| canopymodel /​zmult: exits with status 0 | pass | 0 | 0 |
| /​zmult CHM written | pass | chm_​meters.tif | chm_​meters.tif |
| /​zmult: same cells filled as the feet model | pass | 11 | 11 |
| /​zmult: every cell equals the feet model * 0.3048 (within 0.01 m) | pass | 0 | < 0.01 m |
| canopymodel /​zmult_​ground: exits with status 0 | pass | 0 | 0 |
| /​zmult_​ground CHM written | pass | chm_​ground_​meters.tif | chm_​ground_​meters.tif |
| /​zmult_​ground: meters ground gives the feet CHM (within 0.01 ft) | pass | 0.00002 | < 0.01 ft |
| canopymodel /​zshift_​ground: exits with status 0 | pass | 0 | 0 |
| /​zshift_​ground CHM written | pass | chm_​ground_​shift.tif | chm_​ground_​shift.tif |
| /​zshift_​ground:5 lowers every cell by 5 ft | pass | 0.00001 | < 0.01 ft |

: Automated checks on the example run of `canopymodel`. {#tbl-checks-canopymodel}

