```bat
REM filterdata first_returns
filterdata data/raw/lidar/TC_1372_forest200ft.laz ^
    /output:out/filterdata/first_returns.las ^
    /return:1

REM filterdata ground_class
filterdata data/raw/lidar/TC_1372_forest200ft.laz ^
    /output:out/filterdata/ground_class.las ^
    /class:2

REM filterdata z_band
filterdata data/raw/lidar/TC_1372_forest200ft.laz ^
    /output:out/filterdata/z_band.las ^
    /minz:253 ^
    /maxz:273

REM filterdata /zmult /zshift
filterdata data/raw/lidar/TC_1372_forest200ft.laz ^
    /output:out/zmult/filterdata_meters.las ^
    /zmult:0.3048 ^
    /zshift:-100 ^
    /minz:-22.8856 ^
    /maxz:-16.7896
```

