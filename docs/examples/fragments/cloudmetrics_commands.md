```bat
REM cloudmetrics tile
cloudmetrics data/raw/lidar/TC_1372_forest200ft.laz ^
    /ground:out/ground_dem.tif ^
    /output:out/cloudmetrics_tile.csv ^
    /minht:2 ^
    /strata:0.5,2,5,10,20

REM cloudmetrics /shape
cloudmetrics data/raw/lidar/TC_1372_forest200ft.laz ^
    /ground:out/ground_dem.tif ^
    /output:out/cloudmetrics_plots.csv ^
    /shape:out/clipdata/example_plots.shp ^
    /field:plot_id

REM cloudmetrics /zmult
cloudmetrics data/raw/lidar/TC_1372_forest200ft.laz ^
    /ground:out/ground_dem.tif ^
    /output:out/zmult/cloudmetrics_tile_meters.csv ^
    /minht:0.6096 ^
    /zmult:0.3048

REM cloudmetrics /zmult_ground /zmult
cloudmetrics data/raw/lidar/TC_1372_forest200ft.laz ^
    /ground:out/zmult/ground_dem_meters.tif ^
    /output:out/zmult/cloudmetrics_tile_ground_meters.csv ^
    /minht:0.6096 ^
    /zmult_ground:3.28083989501312 ^
    /zmult:0.3048
```

