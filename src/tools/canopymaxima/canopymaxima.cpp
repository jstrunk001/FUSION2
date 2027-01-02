// canopymaxima.cpp : Individual Tree Top Detection on CHM GeoTIFF (VLM or HighPoints)
//
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/ZTransform.h"
#include "fusion/raster/SurfaceReader.h"
#include "fusion/trees/TreeDetection.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::string ToLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool EndsWithGpkg(const std::string& path) {
    return ToLower(std::filesystem::path(path).extension().string()) == ".gpkg";
}

} // namespace

int main(int argc, char* argv[]) {
    fusion::cli::ArgumentParser parser("canopymaxima", "Individual tree top detection on a CHM raster (variable-window local maxima or HighPoints)");
    parser.SetPositionalArgsUsage("<input_chm.tif>");
    parser.AddOption("output", "Output path for tree tops (.csv table, or .gpkg GeoPackage)", "tree_tops.csv");
    parser.AddOption("output-gpkg", "Optional GeoPackage (.gpkg) path to also write a tree_tops point layer", "");
    parser.AddOption("method", "Tree-top detection method: vlm or highpoints", "vlm");
    parser.AddOption("minht", "Minimum tree height threshold (in output vertical units, after conversion and /zmult//zshift)", "2.0");
    parser.AddOption("mindist", "Minimum horizontal distance between tree tops for highpoints (in output horizontal units, 0 disables)", "0.0");
    parser.AddOption("window-a", "Window polynomial coefficient A (constant, used by vlm)", "0.5");
    parser.AddOption("window-b", "Window polynomial coefficient B (linear, used by vlm)", "0.05");
    parser.AddOption("threads", "Number of threads used to convert the raster to another coordinate system", "4");
    fusion::cli::ZTransform::RegisterOptions(parser);
    fusion::raster::RegisterRasterCrsOptions(parser);

    if (!parser.Parse(argc, argv)) {
        return 0;
    }

    const auto& posArgs = parser.GetPositionalArgs();
    if (posArgs.empty()) {
        std::cerr << "Error: Input CHM raster file is required.\n";
        parser.PrintHelp();
        return 1;
    }

    const std::filesystem::path chmPath = posArgs[0];
    const std::string outputPath = parser.GetOption("output").value_or("tree_tops.csv");
    const std::string outputGpkgOpt = parser.GetOption("output-gpkg").value_or("");
    const std::string methodStr = ToLower(parser.GetOption("method").value_or("vlm"));

    fusion::trees::TreeIdOptions idOpts;
    if (methodStr == "vlm") {
        idOpts.method = fusion::trees::TreeIdMethod::Vlm;
    } else if (methodStr == "highpoints") {
        idOpts.method = fusion::trees::TreeIdMethod::HighPoints;
    } else {
        std::cerr << "Error: /method must be 'vlm' or 'highpoints' (got '" << methodStr << "').\n";
        return 1;
    }

    if (!outputGpkgOpt.empty() && !EndsWithGpkg(outputGpkgOpt)) {
        std::cerr << "Error: /output-gpkg must end in .gpkg.\n";
        return 1;
    }

    std::string error;
    fusion::raster::SurfaceReader::Options readOptions;
    if (!fusion::raster::ReadRasterCrsOptions(parser, readOptions, error)) {
        std::cerr << "Error: " << error << "\n";
        return 1;
    }

    try {
        idOpts.minHeight = std::stod(parser.GetOption("minht").value_or("2.0"));
        idOpts.minDist = std::stod(parser.GetOption("mindist").value_or("0.0"));
        idOpts.windowA = std::stod(parser.GetOption("window-a").value_or("0.5"));
        idOpts.windowB = std::stod(parser.GetOption("window-b").value_or("0.05"));
        readOptions.numThreads = std::max(1, std::stoi(parser.GetOption("threads").value_or("4")));
        readOptions.zTransform = fusion::cli::ZTransform::FromParser(parser);
    } catch (const std::exception&) {
        std::cerr << "Error: /minht, /mindist, /window-a, /window-b, /threads, /zmult, and /zshift must be valid numbers.\n";
        return 1;
    }
    if (!std::isfinite(idOpts.minHeight) || !(idOpts.minDist >= 0.0) || !std::isfinite(idOpts.minDist)) {
        std::cerr << "Error: /minht must be finite and /mindist must be a non-negative finite number.\n";
        return 1;
    }

    fusion::raster::SurfaceReader surface;
    if (!surface.Open(chmPath, readOptions, error)) {
        std::cerr << "Error: " << error << "\n";
        return 1;
    }
    surface.PrintMessages("[CanopyMaxima]");

    std::vector<float> chmData;
    if (!surface.ReadAll(chmData)) {
        std::cerr << "Error: Failed to read CHM band data.\n";
        return 1;
    }

    const fusion::raster::RasterInfo& info = surface.GetInfo();
    const double cellSize = std::abs(info.pixelWidth);
    const fusion::trees::RasterGrid grid{
        info.width, info.height, info.minX, info.maxY, cellSize, surface.NoData(), &chmData
    };

    std::cout << "[CanopyMaxima] Scanning CHM (" << grid.cols << "x" << grid.rows
              << ") using " << methodStr << "... Minimum height: " << idOpts.minHeight << "\n";

    const std::vector<fusion::trees::TreeTop> trees = fusion::trees::DetectTreeTops(grid, idOpts);

    const bool outputIsGpkg = EndsWithGpkg(outputPath);
    if (outputIsGpkg) {
        if (!fusion::trees::WriteTreeTopsGeoPackage(outputPath, trees, info.projectionWKT, error)) {
            std::cerr << "Error: " << error << "\n";
            return 1;
        }
        std::cout << "[CanopyMaxima] Output GeoPackage written to: " << outputPath << "\n";
    } else {
        std::ofstream outFile(outputPath);
        if (!outFile.is_open()) {
            std::cerr << "Error: Failed to create output CSV file: " << outputPath << "\n";
            return 1;
        }

        outFile << "TreeID,X,Y,Height,CrownDiameter\n";
        outFile << std::fixed << std::setprecision(2);
        for (const auto& t : trees) {
            outFile << t.id << "," << t.x << "," << t.y << "," << t.height << "," << t.crownDiameter << "\n";
        }
        outFile.close();
        std::cout << "[CanopyMaxima] Output written to: " << outputPath << "\n";
    }

    if (!outputGpkgOpt.empty() && outputGpkgOpt != outputPath) {
        if (!fusion::trees::WriteTreeTopsGeoPackage(outputGpkgOpt, trees, info.projectionWKT, error)) {
            std::cerr << "Error: " << error << "\n";
            return 1;
        }
        std::cout << "[CanopyMaxima] Output GeoPackage written to: " << outputGpkgOpt << "\n";
    }

    std::cout << "[CanopyMaxima] Successfully detected " << trees.size() << " individual trees.\n";
    return 0;
}
