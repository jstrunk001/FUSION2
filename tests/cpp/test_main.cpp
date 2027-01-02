#include <iostream>

int RunPointFilterTests();
int RunStrataStatBundleTests();
int RunGetModeTests();
int RunLASWriterTests();
int RunChmSmoothingTests();
int RunTreeDetectionTests();
int RunTableWriterTests();
int RunGroundFilterTests();
int RunRasterSamplingTests();
int RunSurfaceStatsTests();
int RunStageRegistryTests();
int RunArgumentParserTests();
int RunPointDensityTests();
int RunTileCellTests();
int RunProjectExtentTests();
int RunPipelineStateTests();
int RunRunFolderTests();
int RunStagePlanTests();
int RunTilePointSourceTests();
int RunHeightRoundingTests();
int RunCrsTests();
int RunLasReprojectionTests();
int RunCrsOptionsTests();
int RunSurfaceReaderTests();
int RunTerrainMetricsTests();
int RunCanopySurfaceMetricsTests();
int RunInputFileLogTests();
int RunRasterWriterTests();
int RunGeoPackageWriterTests();
int RunAcquisitionTests();
int RunGridOriginTests();

int main() {
    int failures = 0;
    failures += RunPointFilterTests();
    failures += RunStrataStatBundleTests();
    failures += RunGetModeTests();
    failures += RunLASWriterTests();
    failures += RunChmSmoothingTests();
    failures += RunTreeDetectionTests();
    failures += RunTableWriterTests();
    failures += RunGroundFilterTests();
    failures += RunRasterSamplingTests();
    failures += RunSurfaceStatsTests();
    failures += RunStageRegistryTests();
    failures += RunArgumentParserTests();
    failures += RunPointDensityTests();
    failures += RunTileCellTests();
    failures += RunProjectExtentTests();
    failures += RunPipelineStateTests();
    failures += RunRunFolderTests();
    failures += RunStagePlanTests();
    failures += RunTilePointSourceTests();
    failures += RunHeightRoundingTests();
    failures += RunCrsTests();
    failures += RunLasReprojectionTests();
    failures += RunCrsOptionsTests();
    failures += RunSurfaceReaderTests();
    failures += RunTerrainMetricsTests();
    failures += RunCanopySurfaceMetricsTests();
    failures += RunInputFileLogTests();
    failures += RunRasterWriterTests();
    failures += RunGeoPackageWriterTests();
    failures += RunAcquisitionTests();
    failures += RunGridOriginTests();

    if (failures == 0) {
        std::cout << "\nAll fusion_tests passed.\n";
    } else {
        std::cout << "\n" << failures << " fusion_tests failure(s).\n";
    }
    return failures == 0 ? 0 : 1;
}
