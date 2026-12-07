```bat
REM gridmetrics
gridmetrics data/raw/lidar/TC_1372_forest200ft.laz out/ground_dem.tif ^
    /cellsize:10 ^
    /outdir:out/gridmetrics ^
    /strata:0.5,2,5,10,20 ^
    /strataraster ^
    /surfstats ^
    /output-table:out/gridmetrics/gridmetrics_table.csv

REM gridmetrics /zmult /zunits:m
gridmetrics data/raw/lidar/TC_1372_forest200ft.laz out/ground_dem.tif ^
    /cellsize:10 ^
    /outdir:out/zmult/gridmetrics_meters ^
    /minht:0.6096 ^
    /zmult:0.3048 ^
    /zunits:m
```

