```text
Usage: treeseg <input_chm.tif> [other /options]
Individual tree crown segmentation on a CHM raster (watershed or McGaughey ray-casting)

Options:
  /noautoz	Keep heights in the unit they are stored in instead of converting them to the height unit of /outcrs (feet to meters, for example)
  /outcellsize:<value>	Cell size of an input raster that is converted to /outcrs, in the horizontal units of /outcrs; left out, the raster's own resolution is kept (default: )
  /zshift:<value>	Add this offset to final elevation/height values after /zmult; height/elevation thresholds apply after this transform (default: 0.0)
  /zmult:<value>	Multiply final elevation/height values by this factor (e.g. 0.3048 for feet to meters); height/elevation thresholds apply after this transform (default: 1.0)
  /output-table:<value>	Output CSV summary table path (default: crown_summary.csv)
  /output-height-raster:<value>	Optional output GeoTIFF path assigning each crown pixel its tree-top height (default: )
  /outcrs:<value>	Coordinate system of the output, as an EPSG code such as EPSG:32610, WKT, a .prj file, or a raster or LAS file whose system to use; an input raster in another system is resampled to it once (bilinear) before anything is computed (default: )
  /method:<value>	Crown segmentation method: watershed or mcgaughey (default: watershed)
  /incrs:<value>	Coordinate system to assume for the input raster instead of the one it declares, in the same forms as /outcrs (default: )
  /threads:<value>	Number of threads used to convert the raster to another coordinate system (default: 4)
  /minht:<value>	Minimum height cutoff for trees and crowns (in output vertical units) (default: 2.0)
  /mindist:<value>	Minimum horizontal distance between tree tops for highpoints (0 disables) (default: 0.0)
  /id-method:<value>	Tree-top seed detection method: highpoints or vlm (default: highpoints)
  /window-b:<value>	Window polynomial coefficient B (used when /id-method:vlm) (default: 0.05)
  /window-a:<value>	Window polynomial coefficient A (used when /id-method:vlm) (default: 0.5)
  /binsize:<value>	Height bin size for watershed hierarchical queue (default: 0.01)
  /mcg-vertices:<value>	Number of polygon vertices for McGaughey ray-casting (>= 3) (default: 16)
  /mcg-smooth:<value>	Polygon smoothing for McGaughey: fusion, simple, or none (default: fusion)
  /mcg-slope-factor:<value>	Slope change factor for McGaughey ray-casting (> 0) (default: 4.0)
  /mcg-height-cutoff:<value>	Relative height cutoff factor for McGaughey ray-casting (between 0 and 1) (default: 0.6666666666666666)
  /mcg-max-dist:<value>	Max distance as a fraction of tree height for McGaughey (> 0) (default: 0.75)
  /output-polygons:<value>	Output GeoPackage (.gpkg) for crown polygons and tree tops (default crown_polygons.gpkg for /method:mcgaughey) (default: )
  /output-raster:<value>	Output GeoTIFF raster path for watershed tree segments (default: crown_segments.tif)
```
