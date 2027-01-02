// canopymodel.cpp : Modernized CanopyModel Executable for FUSION2
//
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/GridOriginOptions.h"
#include "fusion/cli/InputCheckOptions.h"
#include "fusion/cli/ZTransform.h"
#include "fusion/crs/LasCrs.h"
#include "fusion/raster/GDALRaster.h"
#include "fusion/raster/ChmSmoothing.h"
#include "fusion/lidar/InputResolver.h"
#include "fusion/lidar/MergedPointCloudReader.h"
#include "fusion/lidar/LASPointCloud.h"
#include "fusion/lidar/PointFilter.h"
#include "fusion/table/TableWriter.h"

#include <iostream>
#include <vector>
#include <filesystem>
#include <cmath>
#include <algorithm>

int main(int argc, char* argv[]) {
    fusion::cli::ArgumentParser parser("canopymodel", "Generates Canopy Height Model (CHM) GeoTIFF from point cloud");
    parser.SetPositionalArgsUsage("<input.las/laz or directory>");
    parser.AddOption("cellsize", "Output CHM cell size", "1.0");
    fusion::cli::GridOriginOptions::RegisterOptions(parser);
    parser.AddOption("ground", "Path to ground DEM raster for height normalization, or a directory of DTM tiles to mosaic on the fly");
    parser.AddOption("output", "Output GeoTIFF CHM file path");
    parser.AddFlag("slope", "Normalize heights perpendicular to local terrain slope plane");
    parser.AddOption("smooth", "Spatial smoothing window size (e.g. 3 for 3x3 filter)", "");
    parser.AddOption("footprint", "Pulse footprint diameter in horizontal units (9-point disk per return, 0 disables)", "0.0");
    parser.AddOption("fill", "Fill small canopy surface holes using 8-direction IDW; optional max search distance in horizontal units (default 5.0 when /fill is passed with no value; 0 disables)", "");
    parser.AddOption("fill-neighbors", "Minimum directions (1-8) with data or grid edge needed to fill a hole", "6");
    fusion::lidar::PointFilter::RegisterOptions(parser);
    fusion::cli::ZTransform::RegisterOptions(parser);
    fusion::cli::ZTransform::RegisterGroundOptions(parser);
    parser.AddOption("output-table", "Also write a one-band multicolumn table alongside the raster (path ending in .csv or .sqlite) -- omit to skip table output entirely");
    parser.AddFlag("noraster", "Skip writing the GeoTIFF raster -- only valid together with /output-table, since a run must produce at least one output");
    fusion::cli::InputCheckOptions::RegisterOptions(parser);

    if (!parser.Parse(argc, argv)) {
        return 0;
    }
    fusion::cli::InputCheckOptions::Apply(parser);

    const auto& posArgs = parser.GetPositionalArgs();
    if (posArgs.empty()) {
        std::cerr << "Error: Input LAS/LAZ point cloud file or directory is required.\n";
        parser.PrintHelp();
        return 1;
    }

    bool noRaster = parser.HasFlag("noraster");
    bool wantTable = parser.WasExplicit("output-table");
    if (noRaster && !wantTable) {
        std::cerr << "Error: /noraster requires /output-table:<path> -- a run must produce at least one output.\n";
        return 1;
    }

    auto optOutput = parser.GetOption("output");
    if (!noRaster && !optOutput) {
        std::cerr << "Error: /output file parameter is required (or pass /noraster together with /output-table:<path>).\n";
        return 1;
    }

    auto inputFiles = fusion::lidar::ResolveInputFiles(posArgs);
    if (inputFiles.empty()) {
        std::cerr << "Error: No valid .las or .laz files found from input arguments.\n";
        return 1;
    }

    double cellSize = std::stod(parser.GetOption("cellsize").value_or("1.0"));
    if (!(cellSize > 0.0) || !std::isfinite(cellSize)) {
        std::cerr << "Error: /cellsize must be a number greater than 0.\n";
        return 1;
    }
    fusion::cli::GridOriginOptions gridOrigin;
    std::string gridOriginError;
    if (!fusion::cli::GridOriginOptions::FromParser(parser, gridOrigin, gridOriginError)) {
        std::cerr << "Error: " << gridOriginError << "\n";
        return 1;
    }
    bool useSlope = parser.HasFlag("slope");
    
    int smoothWidth = 0;
    if (auto smoothOpt = parser.GetOption("smooth")) {
        if (!smoothOpt->empty()) {
            smoothWidth = std::stoi(*smoothOpt);
        } else {
            smoothWidth = 3;
        }
    } else if (parser.HasFlag("smooth")) {
        smoothWidth = 3;
    }

    double footprintDiameter = 0.0;
    double fillDistance = 0.0;
    int fillNeighbors = 6;
    try {
        footprintDiameter = std::stod(parser.GetOption("footprint").value_or("0.0"));
        if (auto fillOpt = parser.GetOption("fill")) {
            fillDistance = fillOpt->empty() ? 5.0 : std::stod(*fillOpt);
        } else if (parser.HasFlag("fill")) {
            fillDistance = 5.0;
        }
        fillNeighbors = std::stoi(parser.GetOption("fill-neighbors").value_or("6"));
    } catch (const std::exception&) {
        std::cerr << "Error: /footprint, /fill, and /fill-neighbors must be valid numbers.\n";
        return 1;
    }
    if (!(footprintDiameter >= 0.0) || !std::isfinite(footprintDiameter)) {
        std::cerr << "Error: /footprint must be a non-negative finite number.\n";
        return 1;
    }
    if (!(fillDistance >= 0.0) || !std::isfinite(fillDistance)) {
        std::cerr << "Error: /fill must be a non-negative finite number.\n";
        return 1;
    }
    if (fillNeighbors < 1 || fillNeighbors > 8) {
        std::cerr << "Error: /fill-neighbors must be an integer between 1 and 8.\n";
        return 1;
    }

    fusion::raster::GDALRaster groundRaster;
    bool hasGround = false;
    if (auto groundPath = parser.GetOption("ground")) {
        hasGround = groundRaster.Open(*groundPath);
        if (hasGround) {
            std::cout << "[CanopyModel] Loaded ground surface DEM: " << *groundPath << "\n";
        }
    }

    fusion::lidar::MergedPointCloudReader reader;
    if (!reader.Open(inputFiles)) {
        std::cerr << "Error: Failed to open input point cloud(s).\n";
        return 1;
    }

    const auto header = reader.GetHeader();
    const fusion::cli::GridBounds grid = gridOrigin.ComputeGrid(header.minX, header.minY, header.maxX, header.maxY, cellSize);
    int cols = grid.cols;
    int rows = grid.rows;

    std::vector<float> maxElevGrid(cols * rows, -9999.0f);
    double groundPixelSize = hasGround ? groundRaster.GetInfo().pixelWidth : 1.0;
    if (groundPixelSize <= 0) groundPixelSize = 1.0;

    fusion::lidar::PointFilter pointFilter = fusion::lidar::PointFilter::FromParser(parser);
    fusion::cli::ZTransform zTransform = fusion::cli::ZTransform::FromParser(parser);
    fusion::cli::ZTransform groundTransform = fusion::cli::ZTransform::FromGroundParser(parser);

    // Computes one point's canopy height (ground lookup at the point, /slope,
    // /zmult, /zshift). Returns false when the point has no ground value.
    auto computePointHeight = [&](const fusion::lidar::PointRecord& pt, float& cellHeight) -> bool {
        double chmZ = pt.z;
        if (hasGround) {
            auto gz = groundRaster.GetElevation(pt.x, pt.y);
            if (!gz) {
                return false;
            }
            double gzVal = groundTransform.Apply(*gz);
            double normHt = pt.z - gzVal;
            if (useSlope) {
                double gzE = groundTransform.Apply(groundRaster.GetElevation(pt.x + groundPixelSize, pt.y).value_or(*gz));
                double gzW = groundTransform.Apply(groundRaster.GetElevation(pt.x - groundPixelSize, pt.y).value_or(*gz));
                double gzN = groundTransform.Apply(groundRaster.GetElevation(pt.x, pt.y + groundPixelSize).value_or(*gz));
                double gzS = groundTransform.Apply(groundRaster.GetElevation(pt.x, pt.y - groundPixelSize).value_or(*gz));
                double dzdx = (gzE - gzW) / (2.0 * groundPixelSize);
                double dzdy = (gzN - gzS) / (2.0 * groundPixelSize);
                double slopeFactor = std::sqrt(1.0 + dzdx * dzdx + dzdy * dzdy);
                normHt /= slopeFactor;
            }
            chmZ = normHt;
        }
        chmZ = zTransform.Apply(chmZ);
        cellHeight = static_cast<float>(chmZ);
        return true;
    };

    // 9-point pulse footprint offsets (adapted from Lazuli/Lapis MaxPoint).
    // Small negative epsilon biases break exact height ties at the return center
    // so downstream local-maxima tree detection stays deterministic.
    struct FootprintOffset {
        double dx;
        double dy;
        float dz;
    };
    const double fpRadius = footprintDiameter * 0.5;
    const double fpDiag = fpRadius / std::sqrt(2.0);
    constexpr float kFpEps = -1e-6f;
    const FootprintOffset footprintOffsets[9] = {
        {0.0, 0.0, 0.0f},
        {fpRadius, 0.0, kFpEps},
        {-fpRadius, 0.0, kFpEps},
        {0.0, fpRadius, kFpEps},
        {0.0, -fpRadius, kFpEps},
        {fpDiag, fpDiag, 2.0f * kFpEps},
        {fpDiag, -fpDiag, 2.0f * kFpEps},
        {-fpDiag, fpDiag, 2.0f * kFpEps},
        {-fpDiag, -fpDiag, 2.0f * kFpEps},
    };

    constexpr float kChmNodata = -9999.0f;
    // Per-cell maximum height, optionally stamped over a 9-point pulse footprint.
    fusion::lidar::PointRecord pt;
    while (reader.ReadNextPoint(pt)) {
        if (!pointFilter.Keep(pt)) continue;
        if (footprintDiameter == 0.0) {
            int col = 0;
            int row = 0;
            if (!fusion::cli::PointToGridCell(pt.x, pt.y, grid, cellSize, col, row)) continue;
            float cellHeight = 0.0f;
            if (!computePointHeight(pt, cellHeight)) continue;
            const size_t cellIdx = static_cast<size_t>(row) * cols + col;
            if (cellHeight > maxElevGrid[cellIdx]) {
                maxElevGrid[cellIdx] = cellHeight;
            }
        } else {
            float cellHeight = 0.0f;
            if (!computePointHeight(pt, cellHeight)) continue;
            for (const auto& off : footprintOffsets) {
                int col = 0;
                int row = 0;
                if (!fusion::cli::PointToGridCell(pt.x + off.dx, pt.y + off.dy, grid, cellSize, col, row)) continue;
                const size_t cellIdx = static_cast<size_t>(row) * cols + col;
                const float stamped = cellHeight + off.dz;
                if (stamped > maxElevGrid[cellIdx]) {
                    maxElevGrid[cellIdx] = stamped;
                }
            }
        }
    }
    reader.Close();

    // Post-process: smoothing and/or 8-direction IDW hole filling.
    const bool doSmooth = smoothWidth >= 3;
    const bool doFill = fillDistance > 0.0;
    if (doSmooth && smoothWidth % 2 == 0) smoothWidth += 1;
    const double fillCells = fillDistance / cellSize;

    if (doSmooth && doFill) {
        std::cout << "[CanopyModel] Applying " << smoothWidth << "x" << smoothWidth
                  << " spatial smoothing and hole filling (distance " << fillDistance
                  << ", min directions " << fillNeighbors << ")...\n";
        maxElevGrid = fusion::raster::SmoothAndFillCanopy(maxElevGrid, cols, rows, smoothWidth, fillNeighbors, fillCells, kChmNodata);
    } else if (doSmooth) {
        std::cout << "[CanopyModel] Applying " << smoothWidth << "x" << smoothWidth << " spatial smoothing filter...\n";
        maxElevGrid = fusion::raster::SmoothNodataAwareBox(maxElevGrid, cols, rows, smoothWidth, kChmNodata);
    } else if (doFill) {
        std::cout << "[CanopyModel] Filling canopy holes (distance " << fillDistance
                  << ", min directions " << fillNeighbors << ")...\n";
        maxElevGrid = fusion::raster::FillCanopyHoles(maxElevGrid, cols, rows, fillNeighbors, fillCells, kChmNodata);
    }

    double geotransform[6] = { grid.minX, cellSize, 0.0, grid.maxY, 0.0, -cellSize };
    if (!noRaster) {
        fusion::raster::GDALRaster chmRaster;
        if (chmRaster.Create(*optOutput, cols, rows, 1, "Float32", "GTiff", fusion::crs::OutputWktFromLasHeader(header), geotransform, -9999.0)) {
            chmRaster.SetBandDescription(1, "canopy_height");
            chmRaster.WriteBandData(1, maxElevGrid);
            if (!chmRaster.Close()) {
                std::cerr << "Error: could not finish writing raster " << *optOutput << ".\n";
                return fusion::lidar::InputFileLog::Instance().FinishRun(1);
            }
            std::cout << "[CanopyModel] Successfully output CHM GeoTIFF: " << *optOutput << "\n";
        } else {
            std::cerr << "Error: could not create raster " << *optOutput << ".\n";
            return fusion::lidar::InputFileLog::Instance().FinishRun(1);
        }
    }

    if (wantTable) {
        std::vector<fusion::table::BandDef> bandDefs = {{"canopy_height", &maxElevGrid}};
        std::filesystem::path tablePath = *parser.GetOption("output-table");
        if (fusion::table::WriteGridTable(tablePath, cols, rows, geotransform, bandDefs, -9999.0f)) {
            std::cout << "[CanopyModel] Successfully output table: " << tablePath.string() << "\n";
        }
    }

    return fusion::lidar::InputFileLog::Instance().FinishRun(0);
}
