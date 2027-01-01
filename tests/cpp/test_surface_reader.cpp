#include "fusion/raster/CellGrid.h"
#include "fusion/raster/GDALRaster.h"
#include "fusion/raster/SurfaceReader.h"
#include "test_assert.h"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

fusion::crs::CoordRef Crs(const std::string& text) {
    std::string error;
    return fusion::crs::CoordRef::FromText(text, error);
}

// Writes a raster with the given values, 10 m pixels, upper left at
// (500000, 5000000)
void WriteRaster(const std::filesystem::path& path, const std::vector<float>& values, int cols, int rows,
                 const std::string& crsText, double noData, double pixelSize = 10.0) {
    double geotransform[6] = {500000.0, pixelSize, 0.0, 5000000.0, 0.0, -pixelSize};
    fusion::raster::GDALRaster raster;
    raster.Create(path, cols, rows, 1, "Float32", "GTiff", crsText.empty() ? "" : Crs(crsText).WKT(), geotransform, noData);
    raster.WriteBandData(1, values);
    raster.Close();
}

} // namespace

// SurfaceReader: reading a height raster in another coordinate system.
// CellGrid: summarizing it in larger cells.
int RunSurfaceReaderTests() {
    int failures = 0;
    std::cout << "SurfaceReader and CellGrid tests\n";
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "fusion2_surface_reader_tests";
    std::filesystem::create_directories(folder);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::string error;

    // a plane in UTM zone 10: height = 100 + 0.01 x east + 0.02 x south
    const int cols = 300;
    const int rows = 280;
    std::vector<float> plane(static_cast<size_t>(cols) * rows);
    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < cols; ++col) {
            plane[row * cols + col] = static_cast<float>(100.0 + 0.1 * (col + 0.5) + 0.2 * (row + 0.5));
        }
    }
    const std::filesystem::path planePath = folder / "plane.tif";
    WriteRaster(planePath, plane, cols, rows, "EPSG:26910", -9999.0);

    {
        //1. with no options the pixels are as stored, and NaN and infinity are missing
        std::vector<float> values = {1.0f, nan, std::numeric_limits<float>::infinity(), 4.0f};
        WriteRaster(folder / "nan.tif", values, 2, 2, "EPSG:26910", nan);
        fusion::raster::SurfaceReader reader;
        CHECK(reader.Open(folder / "nan.tif", {}, error), failures);
        std::vector<float> read;
        CHECK(reader.ReadAll(read), failures);
        CHECK(!reader.IsConverted() && reader.Message().empty() && reader.Warning().empty(), failures);
        CHECK(read == (std::vector<float>{1.0f, -9999.0f, -9999.0f, 4.0f}), failures);
        CHECK(!reader.ReadWindow(1, 1, 2, 1, read), failures);
    }

    {
        //2. converted to Washington State Plane South in feet: every valid
        //   cell lies on the plane (bilinear is exact on a plane) with its
        //   height in feet
        fusion::raster::SurfaceReader::Options options;
        options.crs.outCrs = Crs("EPSG:2927");
        fusion::raster::SurfaceReader reader;
        CHECK(reader.Open(planePath, options, error), failures);
        CHECK(reader.IsResampled(), failures);
        CHECK(std::abs(reader.HeightFactor() - 3937.0 / 1200.0) < 1e-9, failures);
        CHECK(std::abs(reader.GetInfo().pixelWidth - 32.81) < 0.05, failures);
        std::vector<float> read;
        CHECK(reader.ReadAll(read), failures);

        const auto& toUtm = fusion::crs::CoordTransform::Get(Crs("EPSG:2927"), Crs("EPSG:26910"));
        const auto& info = reader.GetInfo();
        double largestError = 0.0;
        size_t numValid = 0;
        for (int row = 0; row < info.height; ++row) {
            for (int col = 0; col < info.width; ++col) {
                float value = read[static_cast<size_t>(row) * info.width + col];
                double x = fusion::raster::PixelCentreX(info, col);
                double y = fusion::raster::PixelCentreY(info, row);
                toUtm.Transform(&x, &y, nullptr, 1, sizeof(double));
                double east = x - 500000.0;
                double south = 5000000.0 - y;
                bool is_interior = east > 5.0 && east < cols * 10.0 - 5.0 && south > 5.0 && south < rows * 10.0 - 5.0;
                if (value == reader.NoData()) {
                    CHECK(!is_interior, failures);
                    continue;
                }
                ++numValid;
                if (is_interior) {
                    double expected = (100.0 + 0.01 * east + 0.02 * south) * 3937.0 / 1200.0;
                    largestError = std::max(largestError, std::abs(value - expected));
                }
            }
        }
        CHECK(largestError < 1e-3, failures);
        CHECK(std::abs(static_cast<double>(numValid) / (cols * rows) - 1.0) < 0.01, failures);

        //3. a window gives the same values as the whole, on one thread or several
        options.numThreads = 1;
        fusion::raster::SurfaceReader windowReader;
        CHECK(windowReader.Open(planePath, options, error), failures);
        std::vector<float> window;
        CHECK(windowReader.ReadWindow(33, 41, 150, 90, window), failures);
        double largestDifference = 0.0;
        for (int row = 0; row < 90; ++row) {
            for (int col = 0; col < 150; ++col) {
                double difference = window[row * 150 + col] - read[static_cast<size_t>(row + 41) * info.width + col + 33];
                largestDifference = std::max(largestDifference, std::abs(difference));
            }
        }
        CHECK(largestDifference < 1e-3, failures);

        //4. /noautoz leaves heights in meters
        options.crs.convertHeights = false;
        fusion::raster::SurfaceReader meterReader;
        CHECK(meterReader.Open(planePath, options, error), failures);
        CHECK(meterReader.HeightFactor() == 1.0 && meterReader.IsResampled(), failures);
    }

    {
        //5. only the height unit differs: same grid, scaled values
        fusion::raster::SurfaceReader::Options options;
        options.crs.outCrs = Crs("EPSG:26910+6360");   // NAVD88 height in US survey feet
        fusion::raster::SurfaceReader reader;
        CHECK(reader.Open(planePath, options, error), failures);
        CHECK(!reader.IsResampled() && reader.IsConverted(), failures);
        CHECK(reader.GetInfo().width == cols, failures);
        std::vector<float> read;
        CHECK(reader.ReadAll(read), failures);
        CHECK(std::abs(read[0] - plane[0] * 3937.0 / 1200.0) < 1e-3, failures);
    }

    {
        //6. missing pixels: a target cell over a missing pixel is missing, and
        //   one beside it uses only the valid neighbors
        std::vector<float> values(25, 7.0f);
        values[12] = nan;
        WriteRaster(folder / "hole.tif", values, 5, 5, "EPSG:26910", nan);
        fusion::raster::SurfaceReader::Options options;
        options.hasTargetGrid = true;
        options.targetGrid.width = 25;
        options.targetGrid.height = 25;
        options.targetGrid.originX = 500000.0;
        options.targetGrid.originY = 5000000.0;
        options.targetGrid.pixelWidth = 2.0;
        options.targetGrid.pixelHeight = 2.0;
        fusion::raster::SurfaceReader reader;
        CHECK(reader.Open(folder / "hole.tif", options, error), failures);
        std::vector<float> read;
        CHECK(reader.ReadAll(read), failures);
        int numMissing = 0;
        int numSeven = 0;
        for (float value : read) {
            numMissing += value == reader.NoData();
            numSeven += value == 7.0f;
        }
        CHECK(numMissing == 25, failures);
        CHECK(numSeven == 600, failures);
    }

    {
        //7. a raster that declares no system is read as already in /outcrs, with a warning; /incrs says what it is in
        WriteRaster(folder / "none.tif", plane, cols, rows, "", -9999.0);
        fusion::raster::SurfaceReader::Options options;
        options.crs.outCrs = Crs("EPSG:2927");
        fusion::raster::SurfaceReader reader;
        CHECK(reader.Open(folder / "none.tif", options, error), failures);
        CHECK(!reader.IsConverted() && !reader.Warning().empty(), failures);
        options.crs.inCrs = Crs("EPSG:26910");
        CHECK(reader.Open(folder / "none.tif", options, error), failures);
        CHECK(reader.IsResampled(), failures);

        //8. a given cell size starts the grid at a multiple of it
        options.outCellSize = 50.0;
        CHECK(reader.Open(folder / "none.tif", options, error), failures);
        CHECK(reader.GetInfo().pixelWidth == 50.0, failures);
        CHECK(std::abs(std::remainder(reader.GetInfo().originX, 50.0)) < 1e-6, failures);
    }

    {
        //9. means in 30 m cells: the grid starts at multiples of 30, and each
        //   pixel counts once
        fusion::raster::SurfaceReader reader;
        CHECK(reader.Open(planePath, {}, error), failures);
        fusion::raster::CellGridOptions gridOptions;
        gridOptions.cellSize = 30.0;
        fusion::raster::CellGrid grid;
        CHECK(gridOptions.BuildGrid(reader, grid, error), failures);
        CHECK(grid.minX == 499980.0 && grid.maxY == 5000010.0, failures);
        std::vector<double> means;
        CHECK(fusion::raster::AggregateMean(reader, grid, -9999.0, means), failures);
        // the first cell holds pixel columns 0 and rows 0 to 1
        CHECK(std::abs(means[0] - (plane[0] + plane[cols]) / 2.0) < 1e-6, failures);
        size_t numPixels = 0;
        fusion::raster::ForEachCell(reader, grid, [&](size_t, const fusion::raster::CellPixels& pixels) {
            numPixels += static_cast<size_t>(pixels.cols) * pixels.rows;
        });
        CHECK(numPixels == plane.size(), failures);

        //10. /align copies a grid exactly, and refuses one in another system
        fusion::raster::CellGridOptions alignOptions;
        WriteRaster(folder / "align.tif", std::vector<float>(12, 0.0f), 4, 3, "EPSG:26910", -9999.0, 45.0);
        alignOptions.alignPath = folder / "align.tif";
        CHECK(alignOptions.BuildGrid(reader, grid, error), failures);
        CHECK(grid.cols == 4 && grid.rows == 3 && grid.cellSize == 45.0 && grid.minX == 500000.0, failures);
        WriteRaster(folder / "align_other.tif", std::vector<float>(12, 0.0f), 4, 3, "EPSG:2927", -9999.0, 45.0);
        alignOptions.alignPath = folder / "align_other.tif";
        CHECK(!alignOptions.BuildGrid(reader, grid, error), failures);

        //11. cells smaller than a pixel are refused
        gridOptions.cellSize = 5.0;
        CHECK(!gridOptions.BuildGrid(reader, grid, error), failures);
    }

    std::cout << (failures == 0 ? "  OK\n" : "  FAILED\n");
    return failures;
}
