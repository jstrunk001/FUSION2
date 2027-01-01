```text
Usage: qareport <input.las/laz or directory> [other /options]
Checks a lidar acquisition: pulse density, ground returns, and flightlines per cell, with a summary against a target density

Options:
  /noautoz	Do not convert heights between height units (feet to meters, for example) when points are converted to /outcrs or a /ground raster is in another unit than the points; /zmult and /zshift still apply
  /noground	Do not make the ground return raster or count ground voids
  /threads:<value>	Number of worker threads, each reading one file at a time; results do not depend on it (default: 4)
  /extent:<value>	Use only points inside LLX,LLY,URX,URY, in the coordinates and units of the output coordinate system; omit it to use everything the input files cover (default: )
  /incrs:<value>	Coordinate system to assume for every input file (point clouds and rasters) instead of the one each file declares (same forms as /outcrs). Also gives one to files that declare none (default: )
  /outcrs:<value>	Coordinate system of the output: an EPSG code such as EPSG:32610, WKT, a .prj file, or a raster/LAS file whose CRS to use. Points (and a ground raster in another CRS) are converted to it while processing. Without it nothing is converted (default: )
  /return:<value>	Return numbers to keep: /return:1 or /return:1,2 for an explicit list (ranges like /return:1-2 also work), or the mnemonics /return:first, /return:last, /return:only, /return:intermediate. Omit to keep every return. (default: )
  /dtmcrs:<value>	Coordinate system to assume for the /ground elevation raster (the DTM) instead of the one it declares (same forms as /outcrs) (default: )
  /class:<value>	Point classifications to keep. Omit for the default (excludes ASPRS noise classes 7 and 18); /class:all or /class:* keeps every class; /class:2,3,4,5 or /class:1-5 whitelists the listed classes; /class:~7,9,18 blacklists them (keeps every other class). (default: )
  /tolerance:<value>	How far below /target a cell may fall and still pass, as a fraction from 0 to less than 1 (0.01 is 1 percent) (default: 0.01)
  /target:<value>	Target pulse density, in pulses per square meter (default: 8)
  /maxmem:<value>	Largest output grid to hold in memory, in gigabytes; a run that needs more stops before reading (0 = no limit) (default: 32)
  /groundcell:<value>	Cell size of the ground return raster, in units of the output coordinate system, or with a unit: 2m, 6ft, 6usft (default: 2m)
  /cellsize:<value>	Cell size of the pulse density and flightline rasters, in units of the output coordinate system, or with a unit: 10m, 30ft, 30usft (default: 10m)
  /outdir:<value>	Folder for PulseDensity_<cell>.tif, GroundReturns_<cell>.tif, Flightlines_<cell>.tif, and qa_summary.csv (default: .)
```
