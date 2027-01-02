```text
Usage: pipeline <arguments> [other /options]
Multi-tool batch pipeline: tiles/buffers the input once and chains any of the FUSION2 tools per tile

Options:
  /zexact	Forwarded to whichever stage(s) accept it
  /slope	Forwarded to whichever stage(s) accept it
  /nointensity	Forwarded to whichever stage(s) accept it
  /first	Forwarded to whichever stage(s) accept it
  /strictinput	Stop at once with exit code 1 when an input point file is damaged or cannot be read. Without it the run continues with the points that can be read, names the files, and ends with exit code 2
  /noautoz	Do not convert heights between height units (feet to meters, for example) when points are converted to /outcrs or a /ground raster is in another unit than the points; /zmult and /zshift still apply
  /cleanup	Delete the processing subfolder after a fully successful run. Raster stages also need /merge, because their .vrt files read the tiles in that folder
  /merge	Also merge each raster stage's VRT into a single global GeoTIFF
  /retryfailed	Process only tiles with a recorded failed stage
  /rebuild	Ignore recorded state and redo every tile/stage
  /plan	Write the tile list and run description to the processing folder, say what is left to do, and exit without processing
  /topocellsize:<value>	Forwarded to whichever stage(s) accept it (default: )
  /tpiradius:<value>	Forwarded to whichever stage(s) accept it (default: )
  /angle:<value>	Forwarded to whichever stage(s) accept it (default: )
  /zshift_ground:<value>	Forwarded to whichever stage(s) accept it (default: )
  /zmult_ground:<value>	Forwarded to whichever stage(s) accept it (default: )
  /maxz:<value>	Forwarded to whichever stage(s) accept it (default: )
  /minz:<value>	Forwarded to whichever stage(s) accept it (default: )
  /binsize:<value>	Forwarded to whichever stage(s) accept it (default: )
  /mindist:<value>	Forwarded to whichever stage(s) accept it (default: )
  /id-method:<value>	Forwarded to whichever stage(s) accept it (default: )
  /processingdir:<value>	Interim-product/state subfolder (default: <output>/_processing) (default: )
  /heightcut:<value>	Forwarded to whichever stage(s) accept it (default: )
  /zmult:<value>	Forwarded to whichever stage(s) accept it (default: )
  /buffer:<value>	Tile buffer distance (default: 50)
  /outcrs:<value>	Coordinate system of the output: an EPSG code such as EPSG:32610, WKT, a .prj file, or a raster/LAS file whose CRS to use. Points (and a ground raster in another CRS) are converted to it while processing. Without it nothing is converted (default: )
  /pipeline:<value>	Comma-separated ordered list of stages to chain per tile, e.g. groundfilter,canopymodel,canopymaxima (default: )
  /tileorigin:<value>	Use fixed tiles: full tiles of a grid that starts at X,Y, named by column and row, so tile names and edges do not change when the project area does. Needs /cellsize, with the tile size a whole multiple of it (default: )
  /extent:<value>	Project extent LLX,LLY,URX,URY, in the output coordinate system (default: the extent of the input files, snapped to the cell size) (default: )
  /output:<value>	Output directory for finalized rasters/tables (default: )
  /zshift:<value>	Forwarded to whichever stage(s) accept it (default: )
  /toolsdir:<value>	Directory containing the sibling tool .exe files (default: this executable's own directory) (default: )
  /return:<value>	Forwarded to whichever stage(s) accept it (default: )
  /smooth:<value>	Forwarded to whichever stage(s) accept it (default: )
  /tiles:<value>	Comma-separated tile names to process (default: all) (default: )
  /input:<value>	Input directory of LAS/LAZ files, or a single LAS/LAZ file (default: )
  /class:<value>	Forwarded to whichever stage(s) accept it (default: )
  /metrics:<value>	Forwarded to whichever stage(s) accept it (default: )
  /threads:<value>	Number of parallel worker threads (parallel child processes) (default: 4)
  /nodata:<value>	Forwarded to whichever stage(s) accept it (default: )
  /incrs:<value>	Coordinate system to assume for every input file (point clouds and rasters) instead of the one each file declares (same forms as /outcrs). Also gives one to files that declare none (default: )
  /minht:<value>	Forwarded to whichever stage(s) accept it (default: )
  /tool:<value>	Shorthand for a single-stage /pipeline:<name> (default: )
  /method:<value>	Forwarded to whichever stage(s) accept it (default: )
  /fill:<value>	Forwarded to whichever stage(s) accept it (default: )
  /zunits:<value>	Forwarded to whichever stage(s) accept it (default: )
  /dtmcrs:<value>	Coordinate system to assume for the /ground elevation raster (the DTM) instead of the one it declares (same forms as /outcrs) (default: )
  /cellsize:<value>	Forwarded to whichever stage(s) accept it (default: )
  /outlier:<value>	Forwarded to whichever stage(s) accept it (default: )
  /strata:<value>	Forwarded to whichever stage(s) accept it (default: )
  /fill-neighbors:<value>	Forwarded to whichever stage(s) accept it (default: )
  /intstrata:<value>	Forwarded to whichever stage(s) accept it (default: )
  /window-b:<value>	Forwarded to whichever stage(s) accept it (default: )
  /ground:<value>	Forwarded to whichever stage(s) accept it (default: )
  /footprint:<value>	Forwarded to whichever stage(s) accept it (default: )
  /tilesize:<value>	Tile width,height in project units (default: 1000,1000)
  /window-a:<value>	Forwarded to whichever stage(s) accept it (default: )
```
