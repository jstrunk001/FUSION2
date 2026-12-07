```bat
REM canopymodel
canopymodel data/raw/lidar/TC_1372_forest200ft.laz ^
    /ground:out/ground_dem.tif ^
    /cellsize:3 ^
    /output:out/chm.tif

REM canopymodel /smooth:3
canopymodel data/raw/lidar/TC_1372_forest200ft.laz ^
    /ground:out/ground_dem.tif ^
    /cellsize:3 ^
    /output:out/chm_smooth3.tif ^
    /smooth:3

REM canopymodel /slope
canopymodel data/raw/lidar/TC_1372_forest200ft.laz ^
    /ground:out/ground_dem.tif ^
    /cellsize:3 ^
    /output:out/chm_slope.tif ^
    /slope

REM canopymodel /zmult
canopymodel data/raw/lidar/TC_1372_forest200ft.laz ^
    /ground:out/ground_dem.tif ^
    /cellsize:3 ^
    /output:out/zmult/chm_meters.tif ^
    /zmult:0.3048

REM canopymodel /zmult_ground
canopymodel data/raw/lidar/TC_1372_forest200ft.laz ^
    /ground:out/zmult/ground_dem_meters.tif ^
    /cellsize:3 ^
    /output:out/zmult/chm_ground_meters.tif ^
    /zmult_ground:3.28083989501312

REM canopymodel /zshift_ground
canopymodel data/raw/lidar/TC_1372_forest200ft.laz ^
    /ground:out/ground_dem.tif ^
    /cellsize:3 ^
    /output:out/zmult/chm_ground_shift.tif ^
    /zshift_ground:5
```

