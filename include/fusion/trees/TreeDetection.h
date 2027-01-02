#ifndef FUSION_TREES_TREEDETECTION_H
#define FUSION_TREES_TREEDETECTION_H

#include "fusion/vector/GeoPackageWriter.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// Tree-top detection, crown segmentation (watershed and McGaughey ray-casting),
// label-raster polygonization, and GeoPackage export for canopy height models.
//
// HighPoints, Watershed, McGaughey, and label-raster polygonization algorithms
// are adapted from Lazuli/Lapis (University of Washington).

namespace fusion::trees {

// Read-only view of a single-band canopy height raster with square cells.
struct RasterGrid {
    int cols{0};
    int rows{0};
    double minX{0.0};
    double maxY{0.0};
    double cellSize{1.0};
    float noData{-9999.0f};
    const std::vector<float>* data{nullptr};

    double CellCenterX(int col) const { return minX + (col + 0.5) * cellSize; }
    double CellCenterY(int row) const { return maxY - (row + 0.5) * cellSize; }
    float Value(int row, int col) const { return (*data)[static_cast<size_t>(row) * cols + col]; }
    bool IsValid(int row, int col) const;
};

struct TreeTop {
    int64_t id{0};
    int row{0};
    int col{0};
    double x{0.0};
    double y{0.0};
    double height{0.0};
    double crownDiameter{0.0};
};

enum class TreeIdMethod { Vlm, HighPoints };
enum class CrownMethod { Watershed, McGaughey };
enum class McGaugheySmooth { Fusion, Simple, None };

struct TreeIdOptions {
    TreeIdMethod method{TreeIdMethod::Vlm};
    double minHeight{2.0};
    double windowA{0.5};
    double windowB{0.05};
    double minDist{0.0};
};

struct WatershedOptions {
    double minHeight{2.0};
    double binSize{0.01};
};

struct McGaugheyOptions {
    int numVertices{16};
    double slopeChangeFactor{4.0};
    double heightCutoffFactor{2.0 / 3.0};
    double maxDistFactor{3.0 / 4.0};
    McGaugheySmooth smooth{McGaugheySmooth::Fusion};
};

struct CrownPolygon {
    int64_t id{0};
    double x{0.0};
    double y{0.0};
    double height{0.0};
    double area{0.0};
    double radius{0.0};
    int pixelCount{0};
    std::vector<fusion::vector::Polygon> parts;
};

// Detects tree tops on a CHM using either FUSION2's variable-window local
// maxima (Vlm) or Lazuli's 8-neighbor HighPoints with optional minimum spacing.
std::vector<TreeTop> DetectTreeTops(const RasterGrid& grid, const TreeIdOptions& options);

// Nodata-aware bilinear interpolation at map coordinates (x, y), matching
// Lazuli's Raster::extract(x, y, ExtractMethod::bilinear). Returns nullopt when
// outside the raster extent or when all four surrounding cell centers are invalid.
std::optional<float> BilinearExtract(const RasterGrid& grid, double x, double y);

// Hierarchical-queue watershed segmentation seeded from detected tree tops.
// Unassigned/below-cutoff cells receive label 0. If crownHeightGrid is non-null,
// it is populated with each assigned pixel's seed tree-top height (grid.noData
// for unassigned pixels).
std::vector<int32_t> SegmentWatershed(const RasterGrid& grid,
                                      const std::vector<TreeTop>& tops,
                                      const WatershedOptions& options,
                                      std::vector<float>* crownHeightGrid = nullptr);

// Converts a positive-integer label raster into multipolygon crowns using
// 4-connected union-find and topological edge tracing, preserving holes.
std::vector<CrownPolygon> VectorizeLabelRaster(const RasterGrid& grid,
                                               const std::vector<int32_t>& labels,
                                               const std::vector<TreeTop>& tops);

// McGaughey ray-casting crown delineation around each tree top.
std::vector<CrownPolygon> SegmentMcGaughey(const RasterGrid& grid,
                                           const std::vector<TreeTop>& tops,
                                           const McGaugheyOptions& options);

// Planar polygon area helpers (shoelace formula, handles open or closed rings).
double RingArea(const fusion::vector::VertexList& ring);
double MultiPolygonArea(const std::vector<fusion::vector::Polygon>& parts);

// GeoPackage export helpers (single file via GeoPackageWriter).
bool WriteTreeTopsGeoPackage(const std::filesystem::path& outputPath,
                             const std::vector<TreeTop>& tops,
                             const std::string& projectionWKT,
                             std::string& error);

// Writes both "crowns" (MultiPolygon) and "tree_tops" (Point) layers.
bool WriteCrownsGeoPackage(const std::filesystem::path& outputPath,
                           const std::vector<CrownPolygon>& crowns,
                           const std::string& projectionWKT,
                           std::string& error);

} // namespace fusion::trees

#endif // FUSION_TREES_TREEDETECTION_H
