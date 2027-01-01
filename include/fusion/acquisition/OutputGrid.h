#ifndef FUSION_ACQUISITION_OUTPUTGRID_H
#define FUSION_ACQUISITION_OUTPUTGRID_H

#include "fusion/acquisition/PointFileRun.h"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace fusion::acquisition {

// A north-up grid of square cells. Rows count down from the top edge.
struct OutputGrid {
    double minX{0.0};
    double maxY{0.0};
    double cellSize{1.0};
    int64_t cols{0};
    int64_t rows{0};

    // The grid for an extent, laid out as gridmetrics does for a folder of
    // files: the extent is widened so cell edges fall on whole multiples of
    // the cell size. A fixed extent (from /extent) is used as given, and the
    // cells start at its upper left corner.
    static OutputGrid ForExtent(const Extent& extent, double cellSize, bool isFixedExtent);

    size_t NumCells() const { return static_cast<size_t>(cols) * static_cast<size_t>(rows); }
    size_t Index(int64_t col, int64_t row) const { return static_cast<size_t>(row) * static_cast<size_t>(cols) + static_cast<size_t>(col); }
    double CenterX(int64_t col) const { return minX + (static_cast<double>(col) + 0.5) * cellSize; }
    double CenterY(int64_t row) const { return maxY - (static_cast<double>(row) + 0.5) * cellSize; }

    // The cell holding a point. Points on the outer right or bottom edge
    // belong to the last column or row. False for points outside the grid.
    bool FindCell(double x, double y, int64_t& col, int64_t& row) const {
        double colPosition = (x - minX) / cellSize;
        double rowPosition = (maxY - y) / cellSize;
        // rounding can put a point on the outer edge a hair outside it
        constexpr double kEdgeTolerance = 1e-6;
        if (!(colPosition >= -kEdgeTolerance && colPosition <= static_cast<double>(cols) + kEdgeTolerance &&
              rowPosition >= -kEdgeTolerance && rowPosition <= static_cast<double>(rows) + kEdgeTolerance)) {
            return false;
        }
        col = (std::min)((std::max)(static_cast<int64_t>(std::floor(colPosition)), int64_t(0)), cols - 1);
        row = (std::min)((std::max)(static_cast<int64_t>(std::floor(rowPosition)), int64_t(0)), rows - 1);
        return true;
    }
};

// The block of grid cells one file's points can fall in.
struct CellWindow {
    int64_t col0{0};
    int64_t row0{0};
    int64_t cols{0};
    int64_t rows{0};

    // One cell wider than the file's extent on every side, within the grid.
    static CellWindow ForFile(const InputFile& file, const OutputGrid& grid);

    size_t NumCells() const { return static_cast<size_t>(cols) * static_cast<size_t>(rows); }

    // The place of a grid cell in the window; false when it is outside.
    bool Find(int64_t col, int64_t row, size_t& index) const {
        int64_t localCol = col - col0;
        int64_t localRow = row - row0;
        if (localCol < 0 || localCol >= cols || localRow < 0 || localRow >= rows) {
            return false;
        }
        index = static_cast<size_t>(localRow) * static_cast<size_t>(cols) + static_cast<size_t>(localCol);
        return true;
    }
};

// Registers and reads /maxmem, the limit CheckGridMemory applies.
void RegisterMaxMemory(fusion::cli::ArgumentParser& parser);
bool ReadMaxMemory(const fusion::cli::ArgumentParser& parser, double& maxMemoryGB, std::string& error);

// False, with error filled in, when a grid of this many bytes per cell is over
// the limit (0 = no limit) or has more rows or columns than a raster can hold.
bool CheckGridMemory(const OutputGrid& grid, double bytesPerCell, double maxMemoryGB, std::string& error);

constexpr float kRasterNoData = -9999.0f;

// Writes one band as a Float32 GeoTIFF with NoData -9999. The file is written
// as "<name>.partial.tif" and renamed when complete.
bool WriteGridRaster(const std::filesystem::path& path, const OutputGrid& grid, const std::string& projectionWKT,
                     const std::string& bandName, const std::vector<float>& values, std::string& error);

} // namespace fusion::acquisition

#endif // FUSION_ACQUISITION_OUTPUTGRID_H
