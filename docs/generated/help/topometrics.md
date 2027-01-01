```text
Usage: topometrics <input_dem.tif> [other /options]
Computes terrain products (slope, aspect, curvature, solar radiation index, ruggedness, topographic position, mean elevation) from a ground elevation raster

Options:
  /noautoz	Keep heights in the unit they are stored in instead of converting them to the height unit of /outcrs (feet to meters, for example)
  /noraster	Skip writing the GeoTIFF raster -- only valid together with /output-table, since a run must produce at least one output
  /outcellsize:<value>	Cell size of an input raster that is converted to /outcrs, in the horizontal units of /outcrs; left out, the raster's own resolution is kept (default: )
  /output-table:<value>	Also write a multicolumn table alongside the raster (path ending in .csv or .sqlite) -- omit to skip table output entirely (default: )
  /tpiradius:<value>	Comma-separated radii of the topographic position index, one band each, in the horizontal units of the output coordinate system; left out, 500,1000,2000 in meters or 1320,2640,5280 in feet (default: )
  /output:<value>	Output multi-band GeoTIFF raster path (default: topo_metrics.tif)
  /extent:<value>	Area to cover as minX,minY,maxX,maxY in the units of the output coordinate system, with cells starting at its upper left corner; left out, the whole raster is covered and cells start at multiples of /cellsize (default: )
  /zmult:<value>	Multiply final elevation/height values by this factor (e.g. 0.3048 for feet to meters); height/elevation thresholds apply after this transform (default: 1.0)
  /metrics:<value>	Comma-separated products to write, one band each: elevation, slope, aspect, curvature, profile (profile curvature), plan (plan curvature), sri (solar radiation index), tri (topographic ruggedness index), tpi (topographic position index), or all (default: slope,aspect)
  /angle:<value>	Unit of the slope and aspect bands, degrees or radians (default: degrees)
  /align:<value>	Existing raster, such as a gridmetrics output, whose exact cells are used for the output in place of /cellsize and /extent (default: )
  /cellsize:<value>	Output cell size in the horizontal units of the output coordinate system; the ground raster is averaged to these cells before any product is computed, and left out, products are computed at the raster's own resolution (default: )
  /zshift:<value>	Add this offset to final elevation/height values after /zmult; height/elevation thresholds apply after this transform (default: 0.0)
  /outcrs:<value>	Coordinate system of the output, as an EPSG code such as EPSG:32610, WKT, a .prj file, or a raster or LAS file whose system to use; an input raster in another system is resampled to it once (bilinear) before anything is computed (default: )
  /threads:<value>	Number of threads used to convert the raster and compute the products (default: 4)
  /incrs:<value>	Coordinate system to assume for the input raster instead of the one it declares, in the same forms as /outcrs (default: )
```
