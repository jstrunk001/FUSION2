```text
Usage: canopymaxima <input_chm.tif> [other /options]
Individual tree top detection on a CHM raster (variable-window local maxima or HighPoints)

Options:
  /noautoz	Keep heights in the unit they are stored in instead of converting them to the height unit of /outcrs (feet to meters, for example)
  /incrs:<value>	Coordinate system to assume for the input raster instead of the one it declares, in the same forms as /outcrs (default: )
  /outcrs:<value>	Coordinate system of the output, as an EPSG code such as EPSG:32610, WKT, a .prj file, or a raster or LAS file whose system to use; an input raster in another system is resampled to it once (bilinear) before anything is computed (default: )
  /zshift:<value>	Add this offset to final elevation/height values after /zmult; height/elevation thresholds apply after this transform (default: 0.0)
  /threads:<value>	Number of threads used to convert the raster to another coordinate system (default: 4)
  /zmult:<value>	Multiply final elevation/height values by this factor (e.g. 0.3048 for feet to meters); height/elevation thresholds apply after this transform (default: 1.0)
  /window-a:<value>	Window polynomial coefficient A (constant, used by vlm) (default: 0.5)
  /minht:<value>	Minimum tree height threshold (in output vertical units, after conversion and /zmult//zshift) (default: 2.0)
  /method:<value>	Tree-top detection method: vlm or highpoints (default: vlm)
  /outcellsize:<value>	Cell size of an input raster that is converted to /outcrs, in the horizontal units of /outcrs; left out, the raster's own resolution is kept (default: )
  /output-gpkg:<value>	Optional GeoPackage (.gpkg) path to also write a tree_tops point layer (default: )
  /window-b:<value>	Window polynomial coefficient B (linear, used by vlm) (default: 0.05)
  /mindist:<value>	Minimum horizontal distance between tree tops for highpoints (in output horizontal units, 0 disables) (default: 0.0)
  /output:<value>	Output path for tree tops (.csv table, or .gpkg GeoPackage) (default: tree_tops.csv)
```
