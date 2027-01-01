// canopystats.cpp : Summaries of a canopy surface raster in larger cells
//
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/ZTransform.h"
#include "fusion/metrics/CanopySurfaceMetrics.h"
#include "fusion/metrics/SentinelPolicy.h"
#include "fusion/raster/CellGrid.h"
#include "fusion/raster/GDALRaster.h"
#include "fusion/raster/SurfaceReader.h"
#include "fusion/table/TableWriter.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char* argv[]) {
    // 1. options
    fusion::cli::ArgumentParser parser("canopystats", "Summarizes a canopy surface or canopy height raster in larger cells: maximum, mean, standard deviation, and rumple (surface area over flat area)");
    parser.SetPositionalArgsUsage("<canopy_surface.tif>");
    parser.AddOption("output", "Output multi-band GeoTIFF raster path", "canopy_stats.tif");
    parser.AddOption("output-table", "Also write a multicolumn table alongside the raster (path ending in .csv or .sqlite) -- omit to skip table output entirely");
    parser.AddFlag("noraster", "Skip writing the GeoTIFF raster -- only valid together with /output-table, since a run must produce at least one output");
    parser.AddOption("nodata", "Value written to output cells that hold no canopy surface pixel: NA, or a number such as -9999", "-9999");
    parser.AddOption("threads", "Number of threads used to convert the raster to another coordinate system", "4");
    fusion::raster::CellGridOptions::RegisterOptions(parser,
        "Output cell size in the horizontal units of the output coordinate system", "10.0");
    fusion::cli::ZTransform::RegisterOptions(parser);
    fusion::raster::RegisterRasterCrsOptions(parser);

    if (!parser.Parse(argc, argv)) {
        return 0;
    }
    const auto& posArgs = parser.GetPositionalArgs();
    if (posArgs.empty()) {
        std::cerr << "Error: Input canopy surface raster file is required.\n";
        parser.PrintHelp();
        return 1;
    }
    bool noRaster = parser.HasFlag("noraster");
    bool wantTable = parser.WasExplicit("output-table");
    if (noRaster && !wantTable) {
        std::cerr << "Error: /noraster requires /output-table:<path> -- a run must produce at least one output.\n";
        return 1;
    }

    std::string error;
    fusion::raster::SurfaceReader::Options readOptions;
    fusion::raster::CellGridOptions gridOptions;
    if (!fusion::raster::ReadRasterCrsOptions(parser, readOptions, error)
        || !fusion::raster::CellGridOptions::FromParser(parser, gridOptions, error)) {
        std::cerr << "Error: " << error << "\n";
        return 1;
    }
    float outNoData = -9999.0f;
    try {
        outNoData = fusion::metrics::ParseSentinelOption(parser.GetOption("nodata").value_or("-9999")).value;
        readOptions.numThreads = std::max(1, std::stoi(parser.GetOption("threads").value_or("4")));
        readOptions.zTransform = fusion::cli::ZTransform::FromParser(parser);
    } catch (const std::exception&) {
        std::cerr << "Error: /nodata must be NA or a number, and /threads, /zmult and /zshift must be numbers.\n";
        return 1;
    }

    // 2. open the canopy surface in the output coordinate system
    fusion::raster::SurfaceReader canopy;
    if (!canopy.Open(posArgs[0], readOptions, error)) {
        std::cerr << "Error: " << error << "\n";
        return 1;
    }
    canopy.PrintMessages("[CanopyStats]");
    const fusion::raster::RasterInfo& info = canopy.GetInfo();
    fusion::raster::CellGrid cells;
    if (!gridOptions.BuildGrid(canopy, cells, error)) {
        std::cerr << "Error: " << error << "\n";
        return 1;
    }
    std::cout << "[CanopyStats] Summarizing " << info.width << "x" << info.height << " pixels in " << cells.cols << "x"
              << cells.rows << " cells of " << cells.cellSize << "\n";

    // 3. the summaries of each cell
    std::vector<float> maximum(cells.NumCells(), outNoData);
    std::vector<float> mean(cells.NumCells(), outNoData);
    std::vector<float> stdDev(cells.NumCells(), outNoData);
    std::vector<float> rumple(cells.NumCells(), outNoData);
    const double pixelSize = std::abs(info.pixelWidth);
    bool is_read = fusion::raster::ForEachCell(canopy, cells, [&](size_t cellIndex, const fusion::raster::CellPixels& pixels) {
        fusion::metrics::CanopySurfaceSummary summary = fusion::metrics::SummarizeCanopySurface(pixels, pixelSize);
        if (summary.hasValue) {
            maximum[cellIndex] = static_cast<float>(summary.maximum);
            mean[cellIndex] = static_cast<float>(summary.mean);
            stdDev[cellIndex] = static_cast<float>(summary.stdDev);
        }
        if (summary.hasRumple) {
            rumple[cellIndex] = static_cast<float>(summary.rumple);
        }
    });
    if (!is_read) {
        std::cerr << "Error: Failed to read the canopy surface raster.\n";
        return 1;
    }

    // 4. write the outputs
    const std::vector<fusion::table::BandDef> bandDefs = {
        {"csm_max", &maximum},
        {"csm_mean", &mean},
        {"csm_stddev", &stdDev},
        {"csm_rumple", &rumple}
    };
    double geotransform[6] = {cells.minX, cells.cellSize, 0.0, cells.maxY, 0.0, -cells.cellSize};
    if (!noRaster) {
        std::string outputPath = parser.GetOption("output").value_or("canopy_stats.tif");
        fusion::raster::GDALRaster outRaster;
        if (!outRaster.Create(outputPath, cells.cols, cells.rows, static_cast<int>(bandDefs.size()), "Float32", "GTiff",
                              info.projectionWKT, geotransform, outNoData)) {
            std::cerr << "Error: could not create " << outputPath << "\n";
            return 1;
        }
        for (size_t band_i = 0; band_i < bandDefs.size(); ++band_i) {
            int bandNumber = static_cast<int>(band_i) + 1;
            outRaster.SetBandDescription(bandNumber, bandDefs[band_i].name);
            if (!outRaster.WriteBandData(bandNumber, *bandDefs[band_i].data)) {
                std::cerr << "Error: could not write band " << bandDefs[band_i].name << "\n";
                return 1;
            }
        }
        outRaster.Close();
        std::cout << "[CanopyStats] Output multi-band GeoTIFF: " << outputPath << "\n";
    }
    if (wantTable) {
        std::filesystem::path tablePath = *parser.GetOption("output-table");
        if (!fusion::table::WriteGridTable(tablePath, cells.cols, cells.rows, geotransform, bandDefs, outNoData)) {
            return 1;
        }
        std::cout << "[CanopyStats] Successfully output table: " << tablePath.string() << "\n";
    }
    return 0;
}
