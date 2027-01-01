// thindata.cpp : Modernized ThinData Executable for FUSION2
//
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/InputCheckOptions.h"
#include "fusion/cli/ZTransform.h"
#include "fusion/lidar/InputResolver.h"
#include "fusion/lidar/MergedPointCloudReader.h"
#include "fusion/lidar/LASPointCloud.h"
#include "fusion/lidar/PointFilter.h"

#include <iostream>
#include <filesystem>
#include <unordered_set>
#include <cmath>

int main(int argc, char* argv[]) {
    fusion::cli::ArgumentParser parser("thindata", "Spatial Point Cloud Thinning / Decimation Tool");
    parser.SetPositionalArgsUsage("<input.las/laz or directory>");
    parser.AddOption("output", "Output thinned LAS/LAZ file path", "thinned_output.laz");
    parser.AddOption("cellsize", "Grid cell size for 2D spatial thinning (same units as the input)", "1.0");
    fusion::lidar::PointFilter::RegisterOptions(parser);
    fusion::cli::ZTransform::RegisterOptions(parser);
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

    auto inputFiles = fusion::lidar::ResolveInputFiles(posArgs);
    if (inputFiles.empty()) {
        std::cerr << "Error: No valid .las or .laz files found from input arguments.\n";
        return 1;
    }

    std::string outputPath = parser.GetOption("output").value_or("thinned_output.laz");
    double cellSize = std::stod(parser.GetOption("cellsize").value_or("1.0"));

    fusion::lidar::MergedPointCloudReader reader;
    if (!reader.Open(inputFiles)) {
        std::cerr << "Error: Failed to open input point cloud(s).\n";
        return 1;
    }

    fusion::lidar::LASWriter writer;
    if (!writer.Open(outputPath, reader.GetHeader())) {
        std::cerr << "Error: Failed to open output point cloud for writing: " << outputPath << "\n";
        return 1;
    }

    std::cout << "[ThinData] Thinning " << inputFiles.size() << " point cloud file(s) (cell size: " << cellSize << ")...\n";

    fusion::lidar::PointRecord pt;
    uint64_t inCount = 0;
    uint64_t outCount = 0;

    std::unordered_set<uint64_t> occupiedCells;
    fusion::lidar::PointFilter pointFilter = fusion::lidar::PointFilter::FromParser(parser);
    fusion::cli::ZTransform zTransform = fusion::cli::ZTransform::FromParser(parser);

    while (reader.ReadNextPoint(pt)) {
        if (!pointFilter.Keep(pt)) continue;
        inCount++;

        int64_t cellX = static_cast<int64_t>(std::floor(pt.x / cellSize));
        int64_t cellY = static_cast<int64_t>(std::floor(pt.y / cellSize));

        // Pack 2D grid cell coordinate into 64-bit hash key
        uint64_t key = (static_cast<uint64_t>(cellX) & 0xFFFFFFFF) | ((static_cast<uint64_t>(cellY) & 0xFFFFFFFF) << 32);

        if (occupiedCells.find(key) == occupiedCells.end()) {
            occupiedCells.insert(key);
            if (!zTransform.IsIdentity()) pt.z = zTransform.Apply(pt.z);
            writer.WritePoint(pt);
            outCount++;
        }
    }

    reader.Close();
    writer.Close();

    std::cout << "[ThinData] Read " << inCount << " points, retained " << outCount << " points ("
              << (100.0 * outCount / (inCount > 0 ? inCount : 1)) << "%).\n";
    std::cout << "[ThinData] Output written to: " << outputPath << "\n";

    return fusion::lidar::InputFileLog::Instance().FinishRun(0);
}
