#include "fusion/acquisition/OutputGrid.h"

#include "fusion/raster/GDALRaster.h"

#include <limits>
#include <sstream>
#include <system_error>

namespace fusion::acquisition {

OutputGrid OutputGrid::ForExtent(const Extent& extent, double cellSize, bool isFixedExtent) {
    OutputGrid grid;
    grid.cellSize = cellSize;
    if (isFixedExtent) {
        // an extent that is a whole number of cells can come out a hair over it
        constexpr double kTolerance = 1e-9;
        grid.minX = extent.minX;
        grid.maxY = extent.maxY;
        grid.cols = static_cast<int64_t>(std::ceil((extent.maxX - extent.minX) / cellSize - kTolerance));
        grid.rows = static_cast<int64_t>(std::ceil((extent.maxY - extent.minY) / cellSize - kTolerance));
    }else{
        double firstCol = std::floor(extent.minX / cellSize);
        double firstRow = std::floor(extent.minY / cellSize);
        double lastCol = std::ceil(extent.maxX / cellSize);
        double lastRow = std::ceil(extent.maxY / cellSize);
        // points all on one cell edge still need a cell to fall in
        lastCol = (std::max)(lastCol, firstCol + 1.0);
        lastRow = (std::max)(lastRow, firstRow + 1.0);
        grid.minX = firstCol * cellSize;
        grid.maxY = lastRow * cellSize;
        grid.cols = static_cast<int64_t>(lastCol - firstCol);
        grid.rows = static_cast<int64_t>(lastRow - firstRow);
    }
    grid.cols = (std::max)(grid.cols, int64_t(1));
    grid.rows = (std::max)(grid.rows, int64_t(1));
    return grid;
}

CellWindow CellWindow::ForFile(const InputFile& file, const OutputGrid& grid) {
    auto clampTo = [](double position, int64_t count) {
        double last = static_cast<double>(count - 1);
        return static_cast<int64_t>((std::min)((std::max)(std::floor(position), 0.0), last));
    };
    int64_t col0 = clampTo((file.extent.minX - grid.minX) / grid.cellSize - 1.0, grid.cols);
    int64_t col1 = clampTo((file.extent.maxX - grid.minX) / grid.cellSize + 1.0, grid.cols);
    int64_t row0 = clampTo((grid.maxY - file.extent.maxY) / grid.cellSize - 1.0, grid.rows);
    int64_t row1 = clampTo((grid.maxY - file.extent.minY) / grid.cellSize + 1.0, grid.rows);
    return {col0, row0, col1 - col0 + 1, row1 - row0 + 1};
}

void RegisterMaxMemory(fusion::cli::ArgumentParser& parser) {
    parser.AddOption("maxmem", "Largest output grid to hold in memory, in gigabytes; a run that needs more stops before reading (0 = no limit)", "32");
}

bool ReadMaxMemory(const fusion::cli::ArgumentParser& parser, double& maxMemoryGB, std::string& error) {
    if (!ReadNumberOption(parser, "maxmem", maxMemoryGB, error)) {
        return false;
    }
    if (maxMemoryGB < 0.0) {
        error = "/maxmem must be zero or more";
        return false;
    }
    return true;
}

bool CheckGridMemory(const OutputGrid& grid, double bytesPerCell, double maxMemoryGB, std::string& error) {
    std::ostringstream message;
    message.precision(3);
    constexpr int64_t kMaxSide = std::numeric_limits<int>::max();
    if (grid.cols > kMaxSide || grid.rows > kMaxSide) {
        message << "the output grid would be " << grid.cols << " x " << grid.rows << " cells, more than a raster can hold; use a larger cell size";
        error = message.str();
        return false;
    }
    double gigabytes = static_cast<double>(grid.NumCells()) * bytesPerCell / (1024.0 * 1024.0 * 1024.0);
    if (maxMemoryGB > 0.0 && gigabytes > maxMemoryGB) {
        message << "the output grid (" << grid.cols << " x " << grid.rows << " cells) needs about " << gigabytes
                << " GB of memory, over the /maxmem limit of " << maxMemoryGB
                << " GB; use a larger cell size, process the area in parts with /extent, or raise /maxmem";
        error = message.str();
        return false;
    }
    return true;
}

bool WriteGridRaster(const std::filesystem::path& path, const OutputGrid& grid, const std::string& projectionWKT,
                     const std::string& bandName, const std::vector<float>& values, std::string& error) {
    // 1. write under a partial name in the same folder
    std::error_code fileError;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), fileError);
    }
    std::filesystem::path partialPath = path;
    partialPath.replace_extension(".partial.tif");
    const double geotransform[6] = {grid.minX, grid.cellSize, 0.0, grid.maxY, 0.0, -grid.cellSize};
    {
        fusion::raster::GDALRaster raster;
        if (!raster.Create(partialPath, static_cast<int>(grid.cols), static_cast<int>(grid.rows), 1, "Float32", "GTiff",
                           projectionWKT, geotransform, kRasterNoData)) {
            error = "could not create " + partialPath.string();
            return false;
        }
        raster.SetBandDescription(1, bandName);
        bool isWritten = raster.WriteBandData(1, values);
        raster.Close();
        if (!isWritten) {
            error = "could not write " + partialPath.string();
            return false;
        }
    }

    // 2. give it its final name
    std::filesystem::rename(partialPath, path, fileError);
    if (fileError) {
        error = "could not rename " + partialPath.string() + " to " + path.string() + ": " + fileError.message()
                + " (is the file open in another program?)";
        return false;
    }
    return true;
}

} // namespace fusion::acquisition
