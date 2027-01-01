```text
Usage: catalog <input.las/laz or directory> [other /options]
Summarizes LAS/LAZ point cloud acquisition stats and density rasters

Options:
  /strictinput	Stop at once with exit code 1 when an input point file is damaged or cannot be read. Without it the run continues with the points that can be read, names the files, and ends with exit code 2
  /output:<value>	Output CSV summary report file path (default: )
  /density:<value>	Output GeoTIFF point density raster cell size (default: )
```
