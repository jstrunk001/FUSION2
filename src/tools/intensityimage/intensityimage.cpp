// intensityimage.cpp : mean intensity of the returns on a fine grid, with an
// optional height cutoff. The summing is in fusion/acquisition/IntensityImage.h.
#include "fusion/acquisition/GroundLookup.h"
#include "fusion/acquisition/IntensityImage.h"
#include "fusion/acquisition/OutputGrid.h"
#include "fusion/acquisition/PointFileRun.h"
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/GridOriginOptions.h"
#include "fusion/cli/LengthOption.h"
#include "fusion/cli/ZTransform.h"

#include <exception>
#include <filesystem>
#include <iostream>
#include <string>

using namespace fusion::acquisition;

namespace {

int Fail(const std::string& message) {
    std::cerr << "Error: " << message << "\n";
    return kExitCouldNotRun;
}

int Run(int argc, char* argv[]) {
    // 1. options
    fusion::cli::ArgumentParser parser("intensityimage", "Makes an image of mean return intensity on a fine grid");
    parser.SetPositionalArgsUsage("<input.las/laz or directory>");
    parser.AddOption("output", "Path of the GeoTIFF (.tif) to write; values are in the intensity units of the input files", "mean_intensity.tif");
    parser.AddOption("cellsize", "Cell size, in units of the output coordinate system, or with a unit: 1m, 3ft, 3usft", "1m");
    parser.AddOption("minht", "Use only returns at least this high, in output height units after /zmult and /zshift: above the ground with /ground, else compared with the point Z; omit it to use every return");
    parser.AddOption("ground", "Ground elevation raster, or a folder of them, subtracted from the point elevations to give heights for /minht");
    fusion::cli::ZTransform::RegisterOptions(parser);
    fusion::cli::ZTransform::RegisterGroundOptions(parser);
    RunOptions::Register(parser);
    fusion::cli::GridOriginOptions::RegisterOptions(parser, false);
    RegisterMaxMemory(parser);
    if (!parser.Parse(argc, argv)) {
        return kExitGood;
    }
    RunOptions options;
    fusion::cli::GridOriginOptions gridOrigin;
    fusion::cli::LengthOption cell;
    const bool hasCutoff = parser.WasExplicit("minht");
    double cutoff = 0.0;
    double maxMemoryGB = 0.0;
    std::string error;
    if (!RunOptions::FromParser(parser, options, error) ||
        !fusion::cli::GridOriginOptions::FromParser(parser, gridOrigin, error) ||
        !fusion::cli::LengthOption::Parse("cellsize", *parser.GetOption("cellsize"), cell, error) ||
        !ReadNumberOption(parser, "minht", cutoff, error) ||
        !ReadMaxMemory(parser, maxMemoryGB, error)) {
        return Fail(error);
    }
    const std::string groundPath = parser.GetOption("ground").value_or("");
    if (!groundPath.empty() && !hasCutoff) {
        std::cerr << "Warning: /ground is used only with /minht, which was not given; every return with a ground value is used.\n";
    }
    if (hasCutoff && groundPath.empty()) {
        std::cout << "Note: no /ground given, so /minht is compared with the point Z as read.\n";
    }

    // 2. inputs, coordinate system, and ground
    RunInputs inputs;
    if (!PrepareInputs(options, inputs, error)) {
        return Fail(error);
    }
    PrintInputSummary("IntensityImage", inputs);
    if (inputs.isGeographic && cell.metersPerUnit > 0.0) {
        return Fail("the points are in degrees (" + inputs.pointsCrs.Name() + "), so a cell size in meters or feet cannot be used; give a projected system with /outcrs");
    }
    GroundLookup ground;
    std::string groundWarning;
    if (!ground.Open(groundPath, options.crs, inputs, fusion::cli::ZTransform::FromParser(parser),
                     fusion::cli::ZTransform::FromGroundParser(parser), groundWarning, error)) {
        return Fail(error);
    }
    if (!groundWarning.empty()) {
        std::cerr << "Warning: " << groundWarning << "\n";
    }

    // 3. grid
    const double cellSize = cell.InCrsUnits(inputs.metersPerUnit);
    OutputGrid grid;
    if (gridOrigin.hasOrigin) {
        const fusion::cli::GridBounds bounds = gridOrigin.ComputeGrid(
            inputs.extent.minX, inputs.extent.minY, inputs.extent.maxX, inputs.extent.maxY, cellSize);
        grid = {bounds.minX, bounds.maxY, cellSize, bounds.cols, bounds.rows};
    } else {
        grid = OutputGrid::ForExtent(inputs.extent, cellSize, inputs.hasFixedExtent);
    }
    if (!CheckGridMemory(grid, IntensityImage::kBytesPerCell, maxMemoryGB, error)) {
        return Fail(error);
    }
    std::cout << "[IntensityImage] Grid " << grid.cols << " x " << grid.rows << " cells of " << cell.Label(inputs.metersPerUnit)
              << " (" << cellSize << " coordinate units)\n";

    // 4. sum the intensities
    const bool needsHeight = hasCutoff || !groundPath.empty();
    IntensityImage image(grid);
    ReadAllFiles<IntensityImage::FileSums>(
        inputs, options,
        [&](size_t file_i) { return image.StartFile(inputs.files[file_i]); },
        [&](IntensityImage::FileSums& sums, const fusion::lidar::PointRecord& point) {
            if (needsHeight) {
                std::optional<double> height = ground.Height(point.x, point.y, point.z);
                if (!height.has_value() || (hasCutoff && *height < cutoff)) {
                    return;
                }
            }
            image.AddReturn(sums, point.x, point.y, point.intensity);
        },
        [&](IntensityImage::FileSums&& sums) { image.Merge(std::move(sums)); });
    const uint64_t numReturns = image.NumReturns();
    if (numReturns == 0) {
        ReportDamagedFiles("IntensityImage", inputs);
        return Fail("no return passed the filters, so there is no image to write");
    }

    // 5. write the mean
    const std::filesystem::path outputPath = *parser.GetOption("output");
    if (!WriteGridRaster(outputPath, grid, inputs.pointsCrs.WKT(), "mean_intensity", image.Mean(), error)) {
        return Fail(error);
    }
    std::cout << "[IntensityImage] Mean of " << numReturns << " returns written to " << outputPath.string() << "\n";
    return ReportDamagedFiles("IntensityImage", inputs);
}

} // namespace

int main(int argc, char* argv[]) {
    try {
        return Run(argc, argv);
    } catch (const std::exception& problem) {
        return Fail(problem.what());
    }
}
