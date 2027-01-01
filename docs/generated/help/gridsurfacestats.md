```text
Usage: gridsurfacestats <input_surface.tif> [other /options]
Computes surface area ratio, roughness, and (with /reference) cut/fill volume from a DEM/CHM GeoTIFF

Options:
  /noautoz	Keep heights in the unit they are stored in instead of converting them to the height unit of /outcrs (feet to meters, for example)
  /noraster	Skip writing the GeoTIFF raster -- only valid together with /output-table, since a run must produce at least one output
  /outcellsize:<value>	Cell size of an input raster that is converted to /outcrs, in the horizontal units of /outcrs; left out, the raster's own resolution is kept (default: )
  /incrs:<value>	Coordinate system to assume for the input raster instead of the one it declares, in the same forms as /outcrs (default: )
  /outcrs:<value>	Coordinate system of the output, as an EPSG code such as EPSG:32610, WKT, a .prj file, or a raster or LAS file whose system to use; an input raster in another system is resampled to it once (bilinear) before anything is computed (default: )
  /dtmcrs:<value>	Coordinate system to assume for the /reference raster instead of the one it declares, in the same forms as /outcrs (default: )
  /zshift:<value>	Add this offset to final elevation/height values after /zmult; height/elevation thresholds apply after this transform (default: 0.0)
  /threads:<value>	Number of threads used to convert a raster to another coordinate system (default: 4)
  /zmult:<value>	Multiply final elevation/height values by this factor (e.g. 0.3048 for feet to meters); height/elevation thresholds apply after this transform (default: 1.0)
  /output-table:<value>	Also write a multicolumn table alongside the raster (path ending in .csv or .sqlite) -- omit to skip table output entirely (default: )
  /reference:<value>	Second surface raster to subtract for the volume_diff band; it must be on the same grid as the input unless the two are in different coordinate systems or height units, and is then sampled at each output cell center (default: )
  /output:<value>	Output multi-band GeoTIFF raster path (default: surface_stats.tif)
```
