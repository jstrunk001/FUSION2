// gridsurfacestats.cpp : Surface Area Ratio / Roughness / Cut-Fill Volume Executable for FUSION2
//
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/ZTransform.h"
#include "fusion/raster/GDALRaster.h"
#include "fusion/raster/SurfaceReader.h"
#include "fusion/metrics/SurfaceStats.h"
#include "fusion/table/TableWriter.h"

#include <iostream>
#include <vector>
#include <filesystem>
#include <algorithm>
#include <cmath>
#include <string>

int main(int argc, char* argv[]) {
    fusion::cli::ArgumentParser parser("gridsurfacestats", "Computes surface area ratio, roughness, and (with /reference) cut/fill volume from a DEM/CHM GeoTIFF");
    parser.SetPositionalArgsUsage("<input_surface.tif>");
    parser.AddOption("output", "Output multi-band GeoTIFF raster path", "surface_stats.tif");
    parser.AddOption("reference", "Second surface raster to subtract for the volume_diff band; it must be on the same grid as the input unless the two are in different coordinate systems or height units, and is then sampled at each output cell center");
    parser.AddOption("output-table", "Also write a multicolumn table alongside the raster (path ending in .csv or .sqlite) -- omit to skip table output entirely");
    parser.AddFlag("noraster", "Skip writing the GeoTIFF raster -- only valid together with /output-table, since a run must produce at least one output");
    parser.AddOption("threads", "Number of threads used to convert a raster to another coordinate system", "4");
    fusion::cli::ZTransform::RegisterOptions(parser);
    fusion::raster::RegisterRasterCrsOptions(parser, "reference");

    if (!parser.Parse(argc, argv)) {
        return 0;
    }

    const auto& posArgs = parser.GetPositionalArgs();
    if (posArgs.empty()) {
        std::cerr << "Error: Input DEM/CHM GeoTIFF raster file is required.\n";
        parser.PrintHelp();
        return 1;
    }

    bool noRaster = parser.HasFlag("noraster");
    bool wantTable = parser.WasExplicit("output-table");
    if (noRaster && !wantTable) {
        std::cerr << "Error: /noraster requires /output-table:<path> -- a run must produce at least one output.\n";
        return 1;
    }

    std::filesystem::path surfacePath = posArgs[0];
    std::string outputPath = parser.GetOption("output").value_or("surface_stats.tif");

    // 1. open the surface in the coordinate system asked for; NaN pixels come
    //    back as the finite missing value, so the == tests in the surface
    //    statistics work
    fusion::raster::SurfaceReader::Options readOptions;
    std::string error;
    if (!fusion::raster::ReadRasterCrsOptions(parser, readOptions, error)) {
        std::cerr << "Error: " << error << "\n";
        return 1;
    }
    try {
        readOptions.numThreads = std::max(1, std::stoi(parser.GetOption("threads").value_or("4")));
        readOptions.zTransform = fusion::cli::ZTransform::FromParser(parser);
    } catch (const std::exception&) {
        std::cerr << "Error: /threads, /zmult and /zshift must be numbers.\n";
        return 1;
    }
    fusion::raster::SurfaceReader surface;
    if (!surface.Open(surfacePath, readOptions, error)) {
        std::cerr << "Error: " << error << "\n";
        return 1;
    }
    surface.PrintMessages("[GridSurfaceStats]");

    const fusion::raster::RasterInfo& info = surface.GetInfo();
    int cols = info.width;
    int rows = info.height;
    double cellSize = std::abs(info.pixelWidth);
    float noData = surface.NoData();
    std::vector<float> elevation;
    if (!surface.ReadAll(elevation)) {
        std::cerr << "Error: Failed to read surface raster band data.\n";
        return 1;
    }

    // 2. bring the reference surface to the same coordinate system, height
    //    unit, and grid
    std::vector<float> reference;
    bool hasReference = false;
    if (auto refPath = parser.GetOption("reference")) {
        fusion::raster::SurfaceReader::Options referenceOptions = readOptions;
        referenceOptions.crs.outCrs = surface.GetCrs();
        referenceOptions.crs.inCrs = readOptions.crs.dtmCrs;
        referenceOptions.outCellSize = 0.0;
        fusion::raster::SurfaceReader referenceReader;
        bool is_open = referenceReader.Open(*refPath, referenceOptions, error);

        // a raster that is converted, or compared with a converted surface,
        // is sampled at the centers of the surface's cells when the two grids
        // differ; otherwise the two must already match
        bool is_converted = is_open && (surface.IsConverted() || referenceReader.IsConverted());
        if (is_converted && !fusion::raster::IsSameGrid(info, referenceReader.GetInfo())) {
            referenceOptions.hasTargetGrid = true;
            referenceOptions.targetGrid = info;
            is_open = referenceReader.Open(*refPath, referenceOptions, error);
        }
        if (!is_open) {
            std::cerr << "Error: /reference: " << error << "\n";
            return 1;
        }
        referenceReader.PrintMessages("[GridSurfaceStats]");
        const fusion::raster::RasterInfo& refInfo = referenceReader.GetInfo();
        if (refInfo.width != cols || refInfo.height != rows) {
            std::cerr << "Error: /reference raster must be the same cols x rows as the input surface ("
                      << cols << "x" << rows << "), got " << refInfo.width << "x" << refInfo.height << ".\n";
            return 1;
        }
        if (!referenceReader.ReadAll(reference)) {
            std::cerr << "Error: Failed to read reference raster band data.\n";
            return 1;
        }
        // one missing value for both surfaces
        for (float& value : reference) {
            if (value == referenceReader.NoData()) {
                value = noData;
            }
        }
        hasReference = true;
    }

    std::cout << "[GridSurfaceStats] Computing surface area ratio and roughness (" << cols << "x" << rows
              << ")... Cell size: " << cellSize << "\n";

    fusion::metrics::SurfaceStatsGrid grid = fusion::metrics::ComputeSurfaceStatsGrid(
        elevation, cols, rows, cellSize, noData, hasReference ? &reference : nullptr);

    double geotransform[6] = { info.minX, cellSize, 0.0, info.maxY, 0.0, -cellSize };

    if (!noRaster) {
        fusion::raster::GDALRaster outRaster;
        int numBands = hasReference ? 3 : 2;
        if (outRaster.Create(outputPath, cols, rows, numBands, "Float32", "GTiff", info.projectionWKT, geotransform, noData)) {
            outRaster.SetBandDescription(1, "surface_area_ratio");
            outRaster.WriteBandData(1, grid.surfaceAreaRatio);

            outRaster.SetBandDescription(2, "roughness");
            outRaster.WriteBandData(2, grid.roughness);

            if (hasReference) {
                outRaster.SetBandDescription(3, "volume_diff");
                outRaster.WriteBandData(3, grid.volumeDiff);
            }

            outRaster.Close();
            std::cout << "[GridSurfaceStats] Output multi-band GeoTIFF: " << outputPath << "\n";
        }else {
            std::cerr << "Error: could not create " << outputPath << "\n";
            return 1;
        }
    }

    if (wantTable) {
        std::vector<fusion::table::BandDef> bandDefs = {
            {"surface_area_ratio", &grid.surfaceAreaRatio},
            {"roughness", &grid.roughness}
        };
        if (hasReference) {
            bandDefs.push_back({"volume_diff", &grid.volumeDiff});
        }
        std::filesystem::path tablePath = *parser.GetOption("output-table");
        if (fusion::table::WriteGridTable(tablePath, cols, rows, geotransform, bandDefs, noData)) {
            std::cout << "[GridSurfaceStats] Successfully output table: " << tablePath.string() << "\n";
        }else {
            return 1;
        }
    }

    return 0;
}
