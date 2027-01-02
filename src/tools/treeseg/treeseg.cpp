// treeseg.cpp : Individual Tree Crown Segmentation on CHM GeoTIFF (Watershed or McGaughey)
//
#include "fusion/cli/ArgumentParser.h"
#include "fusion/cli/ZTransform.h"
#include "fusion/raster/GDALRaster.h"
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

constexpr double kPi = 3.14159265358979323846;

std::string ToLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool EndsWithGpkg(const std::string& path) {
    return ToLower(std::filesystem::path(path).extension().string()) == ".gpkg";
}

struct CrownSummaryRow {
    int64_t id{0};
    double x{0.0};
    double y{0.0};
    double maxHeight{0.0};
    double area{0.0};
    double radius{0.0};
    int pixelCount{0};
};

} // namespace

int main(int argc, char* argv[]) {
    fusion::cli::ArgumentParser parser("treeseg", "Individual tree crown segmentation on a CHM raster (watershed or McGaughey ray-casting)");
    parser.SetPositionalArgsUsage("<input_chm.tif>");
    parser.AddOption("method", "Crown segmentation method: watershed or mcgaughey", "watershed");
    parser.AddOption("id-method", "Tree-top seed detection method: highpoints or vlm", "highpoints");
    parser.AddOption("minht", "Minimum height cutoff for trees and crowns (in output vertical units)", "2.0");
    parser.AddOption("mindist", "Minimum horizontal distance between tree tops for highpoints (0 disables)", "0.0");
    parser.AddOption("window-a", "Window polynomial coefficient A (used when /id-method:vlm)", "0.5");
    parser.AddOption("window-b", "Window polynomial coefficient B (used when /id-method:vlm)", "0.05");
    parser.AddOption("binsize", "Height bin size for watershed hierarchical queue", "0.01");
    parser.AddOption("mcg-vertices", "Number of polygon vertices for McGaughey ray-casting (>= 3)", "16");
    parser.AddOption("mcg-slope-factor", "Slope change factor for McGaughey ray-casting (> 0)", "4.0");
    parser.AddOption("mcg-height-cutoff", "Relative height cutoff factor for McGaughey ray-casting (between 0 and 1)", "0.6666666666666666");
    parser.AddOption("mcg-max-dist", "Max distance as a fraction of tree height for McGaughey (> 0)", "0.75");
    parser.AddOption("mcg-smooth", "Polygon smoothing for McGaughey: fusion, simple, or none", "fusion");
    parser.AddOption("output-raster", "Output GeoTIFF raster path for watershed tree segments", "crown_segments.tif");
    parser.AddOption("output-height-raster", "Optional output GeoTIFF path assigning each crown pixel its tree-top height", "");
    parser.AddOption("output-polygons", "Output GeoPackage (.gpkg) for crown polygons and tree tops (default crown_polygons.gpkg for /method:mcgaughey)", "");
    parser.AddOption("output-table", "Output CSV summary table path", "crown_summary.csv");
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
    const std::string methodStr = ToLower(parser.GetOption("method").value_or("watershed"));
    const std::string idMethodStr = ToLower(parser.GetOption("id-method").value_or("highpoints"));
    const std::string smoothStr = ToLower(parser.GetOption("mcg-smooth").value_or("fusion"));
    const std::string outGridPath = parser.GetOption("output-raster").value_or("crown_segments.tif");
    const std::string outHeightPath = parser.GetOption("output-height-raster").value_or("");
    std::string outPolyPath = parser.GetOption("output-polygons").value_or("");
    const std::string outCsvPath = parser.GetOption("output-table").value_or("crown_summary.csv");

    fusion::trees::CrownMethod crownMethod;
    if (methodStr == "watershed") {
        crownMethod = fusion::trees::CrownMethod::Watershed;
    } else if (methodStr == "mcgaughey") {
        crownMethod = fusion::trees::CrownMethod::McGaughey;
        if (outPolyPath.empty()) {
            outPolyPath = "crown_polygons.gpkg";
        }
    } else {
        std::cerr << "Error: /method must be 'watershed' or 'mcgaughey' (got '" << methodStr << "').\n";
        return 1;
    }

    fusion::trees::TreeIdOptions idOpts;
    if (idMethodStr == "highpoints") {
        idOpts.method = fusion::trees::TreeIdMethod::HighPoints;
    } else if (idMethodStr == "vlm") {
        idOpts.method = fusion::trees::TreeIdMethod::Vlm;
    } else {
        std::cerr << "Error: /id-method must be 'highpoints' or 'vlm' (got '" << idMethodStr << "').\n";
        return 1;
    }

    fusion::trees::McGaugheyOptions mcgOpts;
    if (smoothStr == "fusion") {
        mcgOpts.smooth = fusion::trees::McGaugheySmooth::Fusion;
    } else if (smoothStr == "simple") {
        mcgOpts.smooth = fusion::trees::McGaugheySmooth::Simple;
    } else if (smoothStr == "none") {
        mcgOpts.smooth = fusion::trees::McGaugheySmooth::None;
    } else {
        std::cerr << "Error: /mcg-smooth must be 'fusion', 'simple', or 'none' (got '" << smoothStr << "').\n";
        return 1;
    }

    if (!outPolyPath.empty() && !EndsWithGpkg(outPolyPath)) {
        std::cerr << "Error: /output-polygons must end in .gpkg.\n";
        return 1;
    }

    std::string error;
    fusion::raster::SurfaceReader::Options readOptions;
    if (!fusion::raster::ReadRasterCrsOptions(parser, readOptions, error)) {
        std::cerr << "Error: " << error << "\n";
        return 1;
    }

    fusion::trees::WatershedOptions wsOpts;
    try {
        idOpts.minHeight = std::stod(parser.GetOption("minht").value_or("2.0"));
        idOpts.minDist = std::stod(parser.GetOption("mindist").value_or("0.0"));
        idOpts.windowA = std::stod(parser.GetOption("window-a").value_or("0.5"));
        idOpts.windowB = std::stod(parser.GetOption("window-b").value_or("0.05"));
        wsOpts.minHeight = idOpts.minHeight;
        wsOpts.binSize = std::stod(parser.GetOption("binsize").value_or("0.01"));
        mcgOpts.numVertices = std::stoi(parser.GetOption("mcg-vertices").value_or("16"));
        mcgOpts.slopeChangeFactor = std::stod(parser.GetOption("mcg-slope-factor").value_or("4.0"));
        mcgOpts.heightCutoffFactor = std::stod(parser.GetOption("mcg-height-cutoff").value_or("0.6666666666666666"));
        mcgOpts.maxDistFactor = std::stod(parser.GetOption("mcg-max-dist").value_or("0.75"));
        readOptions.numThreads = std::max(1, std::stoi(parser.GetOption("threads").value_or("4")));
        readOptions.zTransform = fusion::cli::ZTransform::FromParser(parser);
    } catch (const std::exception&) {
        std::cerr << "Error: numeric option could not be parsed.\n";
        return 1;
    }

    if (!std::isfinite(idOpts.minHeight) || !(idOpts.minDist >= 0.0) || !std::isfinite(idOpts.minDist)) {
        std::cerr << "Error: /minht must be finite and /mindist must be non-negative.\n";
        return 1;
    }
    if (!(wsOpts.binSize > 0.0) || !std::isfinite(wsOpts.binSize)) {
        std::cerr << "Error: /binsize must be greater than 0.\n";
        return 1;
    }
    if (mcgOpts.numVertices < 3) {
        std::cerr << "Error: /mcg-vertices must be at least 3.\n";
        return 1;
    }
    if (!(mcgOpts.slopeChangeFactor > 0.0) || !std::isfinite(mcgOpts.slopeChangeFactor)) {
        std::cerr << "Error: /mcg-slope-factor must be greater than 0.\n";
        return 1;
    }
    if (!(mcgOpts.heightCutoffFactor > 0.0) || !(mcgOpts.heightCutoffFactor < 1.0)) {
        std::cerr << "Error: /mcg-height-cutoff must be strictly between 0 and 1.\n";
        return 1;
    }
    if (!(mcgOpts.maxDistFactor > 0.0) || !std::isfinite(mcgOpts.maxDistFactor)) {
        std::cerr << "Error: /mcg-max-dist must be greater than 0.\n";
        return 1;
    }

    fusion::raster::SurfaceReader surface;
    if (!surface.Open(chmPath, readOptions, error)) {
        std::cerr << "Error: " << error << "\n";
        return 1;
    }
    surface.PrintMessages("[TreeSeg]");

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

    std::cout << "[TreeSeg] Running " << methodStr << " segmentation (seeds: " << idMethodStr
              << ") on CHM (" << grid.cols << "x" << grid.rows << ")... Height cutoff: " << idOpts.minHeight << "\n";

    const std::vector<fusion::trees::TreeTop> tops = fusion::trees::DetectTreeTops(grid, idOpts);
    std::vector<CrownSummaryRow> summaryRows;

    if (crownMethod == fusion::trees::CrownMethod::Watershed) {
        const bool wantHeightRaster = !outHeightPath.empty();
        std::vector<float> crownHeightGrid;
        const std::vector<int32_t> labels = fusion::trees::SegmentWatershed(
            grid, tops, wsOpts, wantHeightRaster ? &crownHeightGrid : nullptr);

        // Write segment ID GeoTIFF.
        double geotransform[6] = {info.minX, cellSize, 0.0, info.maxY, 0.0, -cellSize};
        std::vector<float> segFloatBuffer(labels.size(), 0.0f);
        for (size_t i = 0; i < labels.size(); ++i) {
            segFloatBuffer[i] = static_cast<float>(labels[i]);
        }
        fusion::raster::GDALRaster segRaster;
        if (!segRaster.Create(outGridPath, grid.cols, grid.rows, 1, "Float32", "GTiff", info.projectionWKT, geotransform, 0.0)) {
            std::cerr << "Error: could not create segment raster " << outGridPath << "\n";
            return 1;
        }
        segRaster.SetBandDescription(1, "tree_segment_id");
        segRaster.WriteBandData(1, segFloatBuffer);
        if (!segRaster.Close()) {
            std::cerr << "Error: could not finish writing segment raster " << outGridPath << "\n";
            return 1;
        }
        std::cout << "[TreeSeg] Output segment GeoTIFF: " << outGridPath << "\n";

        // Optional crown height raster (each pixel receives its seed tree's height).
        if (wantHeightRaster) {
            fusion::raster::GDALRaster htRaster;
            if (!htRaster.Create(outHeightPath, grid.cols, grid.rows, 1, "Float32", "GTiff",
                                 info.projectionWKT, geotransform, surface.NoData())) {
                std::cerr << "Error: could not create crown height raster " << outHeightPath << "\n";
                return 1;
            }
            htRaster.SetBandDescription(1, "crown_height");
            htRaster.WriteBandData(1, crownHeightGrid);
            if (!htRaster.Close()) {
                std::cerr << "Error: could not finish writing crown height raster " << outHeightPath << "\n";
                return 1;
            }
            std::cout << "[TreeSeg] Output crown height GeoTIFF: " << outHeightPath << "\n";
        }

        // Optional polygonization to GeoPackage.
        if (!outPolyPath.empty()) {
            const auto crowns = fusion::trees::VectorizeLabelRaster(grid, labels, tops);
            if (!fusion::trees::WriteCrownsGeoPackage(outPolyPath, crowns, info.projectionWKT, error)) {
                std::cerr << "Error: " << error << "\n";
                return 1;
            }
            std::cout << "[TreeSeg] Output crown polygons GeoPackage: " << outPolyPath << "\n";
        }

        // Per-crown summary stats.
        const int64_t maxId = tops.empty() ? 0 : tops.back().id;
        std::vector<int> pixelCounts(static_cast<size_t>(maxId) + 1, 0);
        for (int32_t lbl : labels) {
            if (lbl > 0 && static_cast<size_t>(lbl) < pixelCounts.size()) {
                pixelCounts[static_cast<size_t>(lbl)] += 1;
            }
        }
        const double pixelArea = cellSize * cellSize;
        summaryRows.reserve(tops.size());
        for (const auto& top : tops) {
            const int count = (top.id >= 0 && static_cast<size_t>(top.id) < pixelCounts.size())
                                  ? pixelCounts[static_cast<size_t>(top.id)]
                                  : 0;
            if (count <= 0) continue;
            const double area = static_cast<double>(count) * pixelArea;
            summaryRows.push_back({top.id, top.x, top.y, top.height, area, std::sqrt(area / kPi), count});
        }
    } else {
        const auto crowns = fusion::trees::SegmentMcGaughey(grid, tops, mcgOpts);
        if (!fusion::trees::WriteCrownsGeoPackage(outPolyPath, crowns, info.projectionWKT, error)) {
            std::cerr << "Error: " << error << "\n";
            return 1;
        }
        std::cout << "[TreeSeg] McGaughey produces crown polygons (no segment raster).\n";
        std::cout << "[TreeSeg] Output crown polygons GeoPackage: " << outPolyPath << "\n";

        summaryRows.reserve(crowns.size());
        for (const auto& crown : crowns) {
            summaryRows.push_back({crown.id, crown.x, crown.y, crown.height, crown.area, crown.radius, crown.pixelCount});
        }
    }

    // Write crown summary CSV table.
    std::ofstream csvFile(outCsvPath);
    if (!csvFile.is_open()) {
        std::cerr << "Error: Failed to create output CSV file: " << outCsvPath << "\n";
        return 1;
    }
    csvFile << "TreeID,X,Y,MaxHeight,CrownArea,Radius,PixelCount\n";
    csvFile << std::fixed << std::setprecision(2);
    for (const auto& row : summaryRows) {
        csvFile << row.id << "," << row.x << "," << row.y << ","
                << row.maxHeight << "," << row.area << "," << row.radius << ","
                << row.pixelCount << "\n";
    }
    csvFile.close();
    std::cout << "[TreeSeg] Output crown summary CSV: " << outCsvPath << "\n";
    std::cout << "[TreeSeg] Successfully segmented " << summaryRows.size() << " individual tree crowns.\n";
    return 0;
}
