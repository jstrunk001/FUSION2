```text
Usage: canopystats <canopy_surface.tif> [other /options]
Summarizes a canopy surface or canopy height raster in larger cells: maximum, mean, standard deviation, and rumple (surface area over flat area)

Options:
  /noautoz	Keep heights in the unit they are stored in instead of converting them to the height unit of /outcrs (feet to meters, for example)
  /noraster	Skip writing the GeoTIFF raster -- only valid together with /output-table, since a run must produce at least one output
  /incrs:<value>	Coordinate system to assume for the input raster instead of the one it declares, in the same forms as /outcrs (default: )
  /outcrs:<value>	Coordinate system of the output, as an EPSG code such as EPSG:32610, WKT, a .prj file, or a raster or LAS file whose system to use; an input raster in another system is resampled to it once (bilinear) before anything is computed (default: )
  /zshift:<value>	Add this offset to final elevation/height values after /zmult; height/elevation thresholds apply after this transform (default: 0.0)
  /cellsize:<value>	Output cell size in the horizontal units of the output coordinate system (default: 10.0)
  /align:<value>	Existing raster, such as a gridmetrics output, whose exact cells are used for the output in place of /cellsize and /extent (default: )
  /threads:<value>	Number of threads used to convert the raster to another coordinate system (default: 4)
  /outcellsize:<value>	Cell size of an input raster that is converted to /outcrs, in the horizontal units of /outcrs; left out, the raster's own resolution is kept (default: )
  /nodata:<value>	Value written to output cells that hold no canopy surface pixel: NA, or a number such as -9999 (default: -9999)
  /zmult:<value>	Multiply final elevation/height values by this factor (e.g. 0.3048 for feet to meters); height/elevation thresholds apply after this transform (default: 1.0)
  /output-table:<value>	Also write a multicolumn table alongside the raster (path ending in .csv or .sqlite) -- omit to skip table output entirely (default: )
  /extent:<value>	Area to cover as minX,minY,maxX,maxY in the units of the output coordinate system, with cells starting at its upper left corner; left out, the whole raster is covered and cells start at multiples of /cellsize (default: )
  /output:<value>	Output multi-band GeoTIFF raster path (default: canopy_stats.tif)
```
