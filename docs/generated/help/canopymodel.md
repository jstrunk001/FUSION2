```text
Usage: canopymodel <input.las/laz or directory> [other /options]
Generates Canopy Height Model (CHM) GeoTIFF from point cloud

Options:
  /strictinput	Stop at once with exit code 1 when an input point file is damaged or cannot be read. Without it the run continues with the points that can be read, names the files, and ends with exit code 2
  /noraster	Skip writing the GeoTIFF raster -- only valid together with /output-table, since a run must produce at least one output
  /slope	Normalize heights perpendicular to local terrain slope plane
  /output-table:<value>	Also write a one-band multicolumn table alongside the raster (path ending in .csv or .sqlite) -- omit to skip table output entirely (default: )
  /zshift_ground:<value>	Add this offset to /ground raster elevation values after /zmult_ground, before subtracting from point Z (default: 0.0)
  /zmult_ground:<value>	Multiply /ground raster elevation values by this factor before subtracting from point Z (e.g. 3.28084 for meters to feet) (default: 1.0)
  /cellsize:<value>	Output CHM cell size (default: 1.0)
  /fill:<value>	Fill small canopy surface holes using 8-direction IDW; optional max search distance in horizontal units (default 5.0 when /fill is passed with no value; 0 disables) (default: )
  /extent:<value>	Fixed output grid extent LLX,LLY,URX,URY; cells start at the upper left corner (LLX, URY) (default: )
  /output:<value>	Output GeoTIFF CHM file path (default: )
  /smooth:<value>	Spatial smoothing window size (e.g. 3 for 3x3 filter) (default: )
  /zmult:<value>	Multiply final elevation/height values by this factor (e.g. 0.3048 for feet to meters); height/elevation thresholds apply after this transform (default: 1.0)
  /fill-neighbors:<value>	Minimum directions (1-8) with data or grid edge needed to fill a hole (default: 6)
  /class:<value>	Point classifications to keep. Omit for the default (excludes ASPRS noise classes 7 and 18); /class:all or /class:* keeps every class; /class:2,3,4,5 or /class:1-5 whitelists the listed classes; /class:~7,9,18 blacklists them (keeps every other class). (default: )
  /zshift:<value>	Add this offset to final elevation/height values after /zmult; height/elevation thresholds apply after this transform (default: 0.0)
  /gridorigin:<value>	Anchor point X,Y for cell edges so neighboring tiles line up on one grid (cell edges fall at X + k*cellsize and Y + m*cellsize) (default: )
  /footprint:<value>	Pulse footprint diameter in horizontal units (9-point disk per return, 0 disables) (default: 0.0)
  /ground:<value>	Path to ground DEM raster for height normalization, or a directory of DTM tiles to mosaic on the fly (default: )
  /return:<value>	Return numbers to keep: /return:1 or /return:1,2 for an explicit list (ranges like /return:1-2 also work), or the mnemonics /return:first, /return:last, /return:only, /return:intermediate. Omit to keep every return. (default: )
```
