```text
Usage: flightlines <input.las/laz or directory> [other /options]
Draws each flightline of a lidar acquisition: layers "centerlines" and "extents" in a GeoPackage, one feature per point source ID

Options:
  /noautoz	Do not convert heights between height units (feet to meters, for example) when points are converted to /outcrs or a /ground raster is in another unit than the points; /zmult and /zshift still apply
  /threads:<value>	Number of worker threads, each reading one file at a time; results do not depend on it (default: 4)
  /incrs:<value>	Coordinate system to assume for every input file (point clouds and rasters) instead of the one each file declares (same forms as /outcrs). Also gives one to files that declare none (default: )
  /outcrs:<value>	Coordinate system of the output: an EPSG code such as EPSG:32610, WKT, a .prj file, or a raster/LAS file whose CRS to use. Points (and a ground raster in another CRS) are converted to it while processing. Without it nothing is converted (default: )
  /return:<value>	Return numbers to keep: /return:1 or /return:1,2 for an explicit list (ranges like /return:1-2 also work), or the mnemonics /return:first, /return:last, /return:only, /return:intermediate. Omit to keep every return. (default: )
  /dtmcrs:<value>	Coordinate system to assume for the /ground elevation raster (the DTM) instead of the one it declares (same forms as /outcrs) (default: )
  /class:<value>	Point classifications to keep. Omit for the default (excludes ASPRS noise classes 7 and 18); /class:all or /class:* keeps every class; /class:2,3,4,5 or /class:1-5 whitelists the listed classes; /class:~7,9,18 blacklists them (keeps every other class). (default: )
  /extent:<value>	Use only points inside LLX,LLY,URX,URY, in the coordinates and units of the output coordinate system; omit it to use everything the input files cover (default: )
  /output:<value>	Path of the GeoPackage (.gpkg) to write; lengths are in meters and areas in square meters (default: flightlines.gpkg)
```
