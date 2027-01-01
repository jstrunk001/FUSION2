#ifndef FUSION_RASTER_CELLGRID_H
#define FUSION_RASTER_CELLGRID_H

#include "fusion/cli/ArgumentParser.h"
#include "fusion/raster/SurfaceReader.h"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// Summarizes a fine raster in larger square cells: the grid of those cells,
// and a loop that hands the pixels of each cell to the caller.

namespace fusion::raster {

// A grid of square cells. Row 0 is the northern row.
struct CellGrid {
    int cols{0};
    int rows{0};
    double minX{0.0};
    double maxY{0.0};
    double cellSize{0.0};

    size_t NumCells() const { return static_cast<size_t>(cols) * static_cast<size_t>(rows); }
};

// The options that choose the grid, the same for every tool that summarizes a
// raster in larger cells:
//   /cellsize:<size>             cells start at multiples of the cell size, as
//                                gridmetrics tiles and Lazuli outputs do, so
//                                outputs of neighboring areas line up
//   /extent:<minX,minY,maxX,maxY> cells start at the upper left corner given
//   /align:<raster>              exactly the cells of an existing raster, such
//                                as a gridmetrics output
struct CellGridOptions {
    double cellSize{0.0};   // 0 when the tool has no default and none was given
    bool hasExtent{false};
    double minX{0.0}, minY{0.0}, maxX{0.0}, maxY{0.0};
    std::filesystem::path alignPath;

    bool IsGiven() const { return cellSize > 0.0 || !alignPath.empty(); }

    static void RegisterOptions(fusion::cli::ArgumentParser& parser, const std::string& cellSizeHelp,
                                const std::string& defaultCellSize = "");
    static bool FromParser(const fusion::cli::ArgumentParser& parser, CellGridOptions& options, std::string& error);

    // Builds the grid that covers the surface. Fails when a cell would be
    // smaller than a pixel (some cells would then hold no pixel center) or
    // when the /align raster is in another coordinate system.
    bool BuildGrid(const SurfaceReader& surface, CellGrid& grid, std::string& error) const;
};

// The pixels of one cell, as a block inside a larger array. A pixel belongs
// to the cell its center is in; a center exactly on a border belongs to the
// cell to the right or below.
struct CellPixels {
    const float* first{nullptr};
    size_t rowStride{0};
    int cols{0};
    int rows{0};
    float noData{0.0f};

    float At(int row, int col) const { return first[static_cast<size_t>(row) * rowStride + col]; }
    bool IsMissing(float value) const { return value == noData; }
};

// Calls visit(cell index, pixels) for every cell that holds a pixel center.
// The surface is read one row of cells at a time, so memory is 4 bytes per
// pixel of one cell row (the raster's width times cell size / pixel size).
bool ForEachCell(SurfaceReader& surface, const CellGrid& grid,
                 const std::function<void(size_t cellIndex, const CellPixels& pixels)>& visit);

// The mean of the valid pixels in each cell; outNoData where there is none.
bool AggregateMean(SurfaceReader& surface, const CellGrid& grid, double outNoData, std::vector<double>& means);

} // namespace fusion::raster

#endif // FUSION_RASTER_CELLGRID_H
