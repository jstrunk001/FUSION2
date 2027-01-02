```text
Usage: intensityimage <input.las/laz or directory> [other /options]
Makes an image of mean return intensity on a fine grid

Options:
  /noautoz	Do not convert heights between height units (feet to meters, for example) when points are converted to /outcrs or a /ground raster is in another unit than the points; /zmult and /zshift still apply
  /zmult_ground:<value>	Multiply /ground raster elevation values by this factor before subtracting from point Z (e.g. 3.28084 for meters to feet) (default: 1.0)
  /maxmem:<value>	Largest output grid to hold in memory, in gigabytes; a run that needs more stops before reading (0 = no limit) (default: 32)
  /cellsize:<value>	Cell size, in units of the output coordinate system, or with a unit: 1m, 3ft, 3usft (default: 1m)
  /extent:<value>	Use only points inside LLX,LLY,URX,URY, in the coordinates and units of the output coordinate system; omit it to use everything the input files cover (default: )
  /output:<value>	Path of the GeoTIFF (.tif) to write; values are in the intensity units of the input files (default: mean_intensity.tif)
  /zmult:<value>	Multiply final elevation/height values by this factor (e.g. 0.3048 for feet to meters); height/elevation thresholds apply after this transform (default: 1.0)
  /zshift:<value>	Add this offset to final elevation/height values after /zmult; height/elevation thresholds apply after this transform (default: 0.0)
  /class:<value>	Point classifications to keep. Omit for the default (excludes ASPRS noise classes 7 and 18); /class:all or /class:* keeps every class; /class:2,3,4,5 or /class:1-5 whitelists the listed classes; /class:~7,9,18 blacklists them (keeps every other class). (default: )
  /dtmcrs:<value>	Coordinate system to assume for the /ground elevation raster (the DTM) instead of the one it declares (same forms as /outcrs) (default: )
  /zshift_ground:<value>	Add this offset to /ground raster elevation values after /zmult_ground, before subtracting from point Z (default: 0.0)
  /gridorigin:<value>	Anchor point X,Y for cell edges so neighboring tiles line up on one grid (cell edges fall at X + k*cellsize and Y + m*cellsize) (default: )
  /ground:<value>	Ground elevation raster, or a folder of them, subtracted from the point elevations to give heights for /minht (default: )
  /return:<value>	Return numbers to keep: /return:1 or /return:1,2 for an explicit list (ranges like /return:1-2 also work), or the mnemonics /return:first, /return:last, /return:only, /return:intermediate. Omit to keep every return. (default: )
  /outcrs:<value>	Coordinate system of the output: an EPSG code such as EPSG:32610, WKT, a .prj file, or a raster/LAS file whose CRS to use. Points (and a ground raster in another CRS) are converted to it while processing. Without it nothing is converted (default: )
  /threads:<value>	Number of worker threads, each reading one file at a time; results do not depend on it (default: 4)
  /minht:<value>	Use only returns at least this high, in output height units after /zmult and /zshift: above the ground with /ground, else compared with the point Z; omit it to use every return (default: )
  /incrs:<value>	Coordinate system to assume for every input file (point clouds and rasters) instead of the one each file declares (same forms as /outcrs). Also gives one to files that declare none (default: )
```
