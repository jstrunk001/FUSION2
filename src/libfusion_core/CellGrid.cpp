#include "fusion/raster/CellGrid.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <sstream>

namespace fusion::raster {

void CellGridOptions::RegisterOptions(fusion::cli::ArgumentParser& parser, const std::string& cellSizeHelp,
                                      const std::string& defaultCellSize) {
    parser.AddOption("cellsize", cellSizeHelp, defaultCellSize);
    parser.AddOption("extent",
        "Area to cover as minX,minY,maxX,maxY in the units of the output coordinate system, with cells starting at its upper left corner; left out, the whole raster is covered and cells start at multiples of /cellsize");
    parser.AddOption("align",
        "Existing raster, such as a gridmetrics output, whose exact cells are used for the output in place of /cellsize and /extent");
}

bool CellGridOptions::FromParser(const fusion::cli::ArgumentParser& parser, CellGridOptions& options, std::string& error) {
    options = CellGridOptions();

    // 1. an existing raster gives the whole grid
    if (auto alignText = parser.GetOption("align")) {
        if (parser.WasExplicit("cellsize") || parser.WasExplicit("extent")) {
            error = "/align gives the whole grid and cannot be combined with /cellsize or /extent";
            return false;
        }
        options.alignPath = *alignText;
        return true;
    }

    // 2. the cell size
    if (auto cellSizeText = parser.GetOption("cellsize")) {
        try {
            options.cellSize = std::stod(*cellSizeText);
        } catch (const std::exception&) {
            options.cellSize = 0.0;
        }
        if (!(options.cellSize > 0.0)) {
            error = "/cellsize must be a number above 0";
            return false;
        }
    }

    // 3. the extent
    if (auto extentText = parser.GetOption("extent")) {
        std::stringstream stream(*extentText);
        char comma = ',';
        stream >> options.minX >> comma >> options.minY >> comma >> options.maxX >> comma >> options.maxY;
        if (stream.fail() || options.maxX <= options.minX || options.maxY <= options.minY) {
            error = "/extent must be minX,minY,maxX,maxY";
            return false;
        }
        if (options.cellSize <= 0.0) {
            error = "/extent needs /cellsize";
            return false;
        }
        options.hasExtent = true;
    }
    return true;
}

bool CellGridOptions::BuildGrid(const SurfaceReader& surface, CellGrid& grid, std::string& error) const {
    const RasterInfo& info = surface.GetInfo();

    // 1. the grid
    double numCols = 0.0;
    double numRows = 0.0;
    if (!alignPath.empty()) {
        GDALRaster alignRaster;
        if (!alignRaster.Open(alignPath)) {
            error = "failed to open the /align raster: " + alignPath.string();
            return false;
        }
        const RasterInfo& alignInfo = alignRaster.GetInfo();
        if (std::abs(alignInfo.pixelWidth - alignInfo.pixelHeight) > 1e-6 * std::abs(alignInfo.pixelWidth)) {
            error = "the /align raster does not have square cells";
            return false;
        }
        std::string problem;
        fusion::crs::CoordRef alignCrs;
        if (!alignInfo.projectionWKT.empty()) {
            alignCrs = fusion::crs::CoordRef::FromText(alignInfo.projectionWKT, problem);
        }
        if (!surface.GetCrs().IsConsistentHoriz(alignCrs)) {
            error = "the /align raster is in " + alignCrs.Name() + " but the output is in " + surface.GetCrs().Name()
                    + "; give /outcrs:" + alignPath.string() + " to convert to its system";
            return false;
        }
        grid.minX = alignInfo.originX;
        grid.maxY = alignInfo.originY;
        grid.cellSize = alignInfo.pixelWidth;
        numCols = alignInfo.width;
        numRows = alignInfo.height;
    }else if (hasExtent) {
        grid.cellSize = cellSize;
        grid.minX = minX;
        grid.maxY = maxY;
        numCols = std::ceil((maxX - minX) / cellSize - 1e-6);
        numRows = std::ceil((maxY - minY) / cellSize - 1e-6);
    }else {
        double firstCol = std::floor(info.minX / cellSize + 1e-6);
        double lastCol = std::ceil(info.maxX / cellSize - 1e-6);
        double firstRow = std::floor(info.minY / cellSize + 1e-6);
        double lastRow = std::ceil(info.maxY / cellSize - 1e-6);
        grid.cellSize = cellSize;
        grid.minX = firstCol * cellSize;
        grid.maxY = lastRow * cellSize;
        numCols = lastCol - firstCol;
        numRows = lastRow - firstRow;
    }
    if (numCols > std::numeric_limits<int>::max() || numRows > std::numeric_limits<int>::max()) {
        error = "the output grid would have too many cells";
        return false;
    }
    grid.cols = std::max(1, static_cast<int>(numCols));
    grid.rows = std::max(1, static_cast<int>(numRows));

    // 2. every cell must be able to hold a pixel center
    double pixelSize = std::max(std::abs(info.pixelWidth), std::abs(info.pixelHeight));
    if (grid.cellSize < pixelSize * (1.0 - 1e-6)) {
        std::ostringstream text;
        text << "the output cells (" << grid.cellSize << ") are smaller than the raster's pixels (" << pixelSize << ")";
        error = text.str();
        return false;
    }
    return true;
}

bool ForEachCell(SurfaceReader& surface, const CellGrid& grid,
                 const std::function<void(size_t cellIndex, const CellPixels& pixels)>& visit) {
    const RasterInfo& info = surface.GetInfo();

    // 1. the first pixel column (or row) whose center is at or past a cell
    //    border; the small allowance keeps rounding from splitting ties
    auto firstPixelAt = [](double distance, double pixelSize, int numPixels) {
        double position = std::ceil(distance / pixelSize - 0.5 - 1e-6);
        return static_cast<int>(std::clamp(position, 0.0, static_cast<double>(numPixels)));
    };
    std::vector<int> colStart(static_cast<size_t>(grid.cols) + 1);
    std::vector<int> rowStart(static_cast<size_t>(grid.rows) + 1);
    for (int col = 0; col <= grid.cols; ++col) {
        colStart[col] = firstPixelAt(grid.minX + col * grid.cellSize - info.originX, info.pixelWidth, info.width);
    }
    for (int row = 0; row <= grid.rows; ++row) {
        rowStart[row] = firstPixelAt(info.originY - (grid.maxY - row * grid.cellSize), info.pixelHeight, info.height);
    }
    const int blockCol = colStart.front();
    const int blockWidth = colStart.back() - blockCol;
    if (blockWidth <= 0) {
        return true;
    }

    // 2. one row of cells at a time
    std::vector<float> block;
    for (int row = 0; row < grid.rows; ++row) {
        const int blockHeight = rowStart[row + 1] - rowStart[row];
        if (blockHeight <= 0) {
            continue;
        }
        if (!surface.ReadWindow(blockCol, rowStart[row], blockWidth, blockHeight, block)) {
            return false;
        }
        for (int col = 0; col < grid.cols; ++col) {
            CellPixels pixels;
            pixels.cols = colStart[col + 1] - colStart[col];
            pixels.rows = blockHeight;
            if (pixels.cols <= 0) {
                continue;
            }
            pixels.first = block.data() + (colStart[col] - blockCol);
            pixels.rowStride = static_cast<size_t>(blockWidth);
            pixels.noData = surface.NoData();
            visit(static_cast<size_t>(row) * grid.cols + col, pixels);
        }
    }
    return true;
}

bool AggregateMean(SurfaceReader& surface, const CellGrid& grid, double outNoData, std::vector<double>& means) {
    means.assign(grid.NumCells(), outNoData);
    return ForEachCell(surface, grid, [&](size_t cellIndex, const CellPixels& pixels) {
        double sum = 0.0;
        size_t count = 0;
        for (int row = 0; row < pixels.rows; ++row) {
            for (int col = 0; col < pixels.cols; ++col) {
                float value = pixels.At(row, col);
                if (!pixels.IsMissing(value)) {
                    sum += value;
                    ++count;
                }
            }
        }
        if (count > 0) {
            means[cellIndex] = sum / static_cast<double>(count);
        }
    });
}

} // namespace fusion::raster
