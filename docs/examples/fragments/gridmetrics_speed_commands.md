```bat
REM gridmetrics /threads:1
gridmetrics data/raw/dsm_source_examples/site_grays_harbor/naip3d_dsm.tif data/raw/lidar_dtm_examples/site_grays_harbor/usgs_lidar_dtm.tif ^
    /cellsize:20 ^
    /minht:2 ^
    /outdir:out/gridmetrics_speed/threads_1 ^
    /output-table:out/gridmetrics_speed/threads_1/threads_1_table.csv ^
    /threads:1

REM gridmetrics /threads:16
gridmetrics data/raw/dsm_source_examples/site_grays_harbor/naip3d_dsm.tif data/raw/lidar_dtm_examples/site_grays_harbor/usgs_lidar_dtm.tif ^
    /cellsize:20 ^
    /minht:2 ^
    /outdir:out/gridmetrics_speed/threads_16 ^
    /output-table:out/gridmetrics_speed/threads_16/threads_16_table.csv ^
    /threads:16

REM gridmetrics on a block of the surface
gridmetrics out/gridmetrics_speed/naip3d_dsm_block.tif data/raw/lidar_dtm_examples/site_grays_harbor/usgs_lidar_dtm.tif ^
    /cellsize:20 ^
    /minht:2 ^
    /outdir:out/gridmetrics_speed/ground_block ^
    /output-table:out/gridmetrics_speed/ground_block/ground_block_table.csv

REM gridmetrics on a ZSTD copy
gridmetrics out/gridmetrics_speed/naip3d_dsm_zstd.tif data/raw/lidar_dtm_examples/site_grays_harbor/usgs_lidar_dtm.tif ^
    /cellsize:20 ^
    /minht:2 ^
    /outdir:out/gridmetrics_speed/zstd ^
    /output-table:out/gridmetrics_speed/zstd/zstd_table.csv

REM gridmetrics on a LERC copy
gridmetrics out/gridmetrics_speed/naip3d_dsm_lerc.tif data/raw/lidar_dtm_examples/site_grays_harbor/usgs_lidar_dtm.tif ^
    /cellsize:20 ^
    /minht:2 ^
    /outdir:out/gridmetrics_speed/lerc ^
    /output-table:out/gridmetrics_speed/lerc/lerc_table.csv
```

