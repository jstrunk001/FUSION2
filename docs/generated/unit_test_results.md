```text
ERROR 1: JSON parsing error: continue (at offset 31)
PointFilter tests
  all passed
StrataStatBundle tests
  all passed
GetMode (via ComputePointStatBundle) tests
  all passed
LASWriter/LASReader round-trip tests
  all passed
ChmSmoothing tests
  all passed
TreeDetection tests
  all passed
TableWriter tests
  all passed
GroundFilter (Kraus & Pfeifer) tests
  ground kept 30625/30625 (under canopy 625/625), canopy misclassified 0/10000
  unsupported crown: fine only misclassifies 51 canopy points; with coarse stage 0 (ground kept 36400/36400)
  all passed
GDALRaster::GetElevation tests
  all passed
SurfaceStats tests
  all passed
StageRegistry tests
  all passed
ArgumentParser tests
  all passed
Point-count raster (catalog /density) tests
  all passed
TileCellForPoint tests
  all passed
ResolveProjectExtent tests
  all passed
PipelineState tests
  all passed
RunFolder tests
  all passed
StagePlan tests
  all passed
Tile point source tests
  all passed
Height rounding and BilinearSampler tests
  all passed
CRS layer tests
  all CRS layer tests passed
LAS CRS reading and reprojection tests
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_reproj_no_crs.las declares no usable coordinate system, so its coordinates are taken as already in the output CRS
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_reproj_evlr_past_end.las: damaged (extended record 1 of 2, which may hold the coordinate system, lies outside the file (byte 1000300375 of 302039))
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_reproj_evlr_long.las: damaged (extended record 2 of 2, which may hold the coordinate system, runs past the end of the file)
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_reproj_evlr_huge_start.las: damaged (extended record 1 of 2, which may hold the coordinate system, lies outside the file (byte 13835058055282464087 of 302039))
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_reproj_evlr_huge_length.las: damaged (extended record 2 of 2, which may hold the coordinate system, runs past the end of the file)
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_reproj_evlr_none.las declares no usable coordinate system, so its coordinates are taken as already in the output CRS
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_reproj_evlr_past_end.laz: damaged (extended record 1 of 2, which may hold the coordinate system, lies outside the file (byte 1000000958 of 2622))
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_reproj_evlr_long.laz: damaged (extended record 2 of 2, which may hold the coordinate system, runs past the end of the file)
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_reproj_evlr_huge_start.laz: damaged (extended record 1 of 2, which may hold the coordinate system, lies outside the file (byte 13835058055282164670 of 2622))
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_reproj_evlr_huge_length.laz: damaged (extended record 2 of 2, which may hold the coordinate system, runs past the end of the file)
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_reproj_evlr_none.laz declares no usable coordinate system, so its coordinates are taken as already in the output CRS
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_input_half.laz: damaged, read 59567 of 120000 points (reading point 59567 of 120000 total points)
  all LAS CRS tests passed
CRS options tests (input survey, missing CRS, ground conversion)
  all CRS options tests passed
SurfaceReader and CellGrid tests
  OK
TerrainMetrics tests
  OK
CanopySurfaceMetrics tests
  OK
Input file log tests
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_input_half.laz: damaged, read 59567 of 120000 points (reading point 59567 of 120000 total points)
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_input_half.las: damaged, read 59995 of 120000 points (reading point 59995 of 120000 total points)
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_input_half.las: damaged, read 59995 of 120000 points (reading point 59995 of 120000 total points)
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_input_empty.laz: could not be read (reading header.file_signature)
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_input_noise.laz: could not be read (wrong file_signature. not a LAS/LAZ file.)
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_input_tiles\half.laz: damaged, read 59567 of 120000 points (reading point 59567 of 120000 total points)
Warning: input file C:\Users\Jacob\AppData\Local\Temp\fusion_tests_input_tiles\half.laz: damaged, read 59567 of 120000 points (reading point 59567 of 120000 total points)
Warning: input file file_7, a.laz: damaged, read 40 of 100 points (cut "short")
Warning: 1 input point file(s) were damaged or could not be read:
  file_7, a.laz: damaged, read 40 of 100 points (cut "short")
The outputs were written from the points that could be read, so they are incomplete where these files lie (exit code 2).
Warning: 1 input point file(s) were damaged or could not be read:
  file_7, a.laz: damaged, read 40 of 100 points (cut "short")
Warning: input file gone.laz: could not be read
_tiffWriteProc: No such file or directory.
_tiffWriteProc: No such file or directory.
  0 failure(s)
Raster writer tests
  full-disk stand-in: writes succeeded, close failed
  0 failure(s)
GeoPackageWriter tests
  all passed
Acquisition product tests (quality report, flightlines, intensity image)
  all passed
GridOriginOptions tests
  all passed

All fusion_tests passed.
```
