#include "fusion/raster/SurfaceReader.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <iostream>
#include <limits>
#include <sstream>
#include <thread>

namespace fusion::raster {

namespace {

// Exact coordinates are computed every kNodeStep cells along a row and
// interpolated between, when that is accurate to kMaxNodeError source pixels
constexpr int kNodeStep = 8;
constexpr double kMaxNodeError = 0.001;

std::string NameAndCodes(const fusion::crs::CoordRef& crs) {
    return crs.Name() + " (" + crs.Codes() + ")";
}

void SetBounds(RasterInfo& info) {
    info.minX = info.originX;
    info.maxY = info.originY;
    info.maxX = info.originX + info.width * info.pixelWidth;
    info.minY = info.originY - info.height * info.pixelHeight;
}

} // namespace

bool SurfaceReader::Open(const std::filesystem::path& path, const Options& options, std::string& error) {
    error.clear();
    m_options = options;
    m_targetToSource = nullptr;
    m_isResampled = false;
    m_heightFactor = 1.0;
    m_chunkSize = 256;
    m_message.clear();
    m_warning.clear();

    // 1. open the file
    if (!m_source.Open(path)) {
        error = "failed to open raster: " + path.string();
        return false;
    }
    if (options.band < 1 || options.band > m_source.GetNumBands()) {
        error = path.string() + " has no band " + std::to_string(options.band);
        return false;
    }
    m_info = m_source.GetInfo();
    if (!std::isfinite(m_info.noDataValue)) {
        m_info.noDataValue = -9999.0;
    }

    // 2. the system the raster is in: /incrs, else what it declares
    fusion::crs::CoordRef sourceCrs = options.crs.inCrs;
    if (!sourceCrs.IsEmpty()) {
        m_info.projectionWKT = sourceCrs.WKT();
    }else if (!m_info.projectionWKT.empty()) {
        std::string problem;
        sourceCrs = fusion::crs::CoordRef::FromText(m_info.projectionWKT, problem);
    }
    m_crs = sourceCrs;

    // 3. what has to change to reach /outcrs
    const fusion::crs::CoordRef& targetCrs = options.crs.outCrs;
    const fusion::crs::CoordTransform* sourceToTarget = nullptr;
    if (!targetCrs.IsEmpty()) {
        m_crs = targetCrs;
        m_info.projectionWKT = targetCrs.WKT();
        if (sourceCrs.IsEmpty()) {
            m_warning = path.filename().string() + " declares no coordinate system and is read as already in "
                        + NameAndCodes(targetCrs) + "; give /incrs to say what it is in.";
        }else {
            bool is_horizontal_different = !sourceCrs.IsConsistentHoriz(targetCrs);
            bool is_unit_different = options.crs.convertHeights && !sourceCrs.IsConsistentZUnits(targetCrs);
            if (is_horizontal_different || is_unit_different) {
                const fusion::crs::CoordTransform& forward = fusion::crs::CoordTransform::Get(sourceCrs, targetCrs);
                const fusion::crs::CoordTransform& backward = fusion::crs::CoordTransform::Get(targetCrs, sourceCrs);
                if (!forward.IsValid() || !backward.IsValid()) {
                    error = "no conversion from " + NameAndCodes(sourceCrs) + " to " + NameAndCodes(targetCrs)
                            + " could be built: " + (forward.IsValid() ? backward.Error() : forward.Error());
                    return false;
                }
                if (is_unit_different) {
                    m_heightFactor = forward.ZFactor();
                }
                if (is_horizontal_different) {
                    sourceToTarget = &forward;
                    m_targetToSource = &backward;
                    m_isResampled = true;
                    if (forward.IsBallpark()) {
                        m_warning = "PROJ found no exact datum shift from " + NameAndCodes(sourceCrs) + " to "
                                    + NameAndCodes(targetCrs) + "; positions can be off by meters.";
                    }
                }
            }
        }
    }

    // 4. the output grid
    if (options.hasTargetGrid) {
        m_isResampled = true;
        m_info.width = options.targetGrid.width;
        m_info.height = options.targetGrid.height;
        m_info.originX = options.targetGrid.originX;
        m_info.originY = options.targetGrid.originY;
        m_info.pixelWidth = std::abs(options.targetGrid.pixelWidth);
        m_info.pixelHeight = std::abs(options.targetGrid.pixelHeight);
        SetBounds(m_info);

        // one cell step measured in source pixels sets the size of a chunk
        std::vector<double> stepX = {PixelCentreX(m_info, m_info.width / 2), PixelCentreX(m_info, m_info.width / 2 + 1)};
        std::vector<double> stepY(2, PixelCentreY(m_info, m_info.height / 2));
        ToSourcePixels(stepX, stepY);
        double pixelsPerCell = std::hypot(stepX[1] - stepX[0], stepY[1] - stepY[0]);
        if (std::isfinite(pixelsPerCell) && pixelsPerCell > 1.0) {
            m_chunkSize = std::max(16, static_cast<int>(256.0 / pixelsPerCell));
        }
    }else if (m_isResampled) {
        if (!ChooseOutputGrid(*sourceToTarget, error)) {
            return false;
        }
    }else if (options.outCellSize > 0.0) {
        m_warning += (m_warning.empty() ? "" : " ");
        m_warning += "/outcellsize is ignored: the raster is not converted to another horizontal coordinate system.";
    }

    // 5. say what is done
    std::ostringstream text;
    if (m_isResampled) {
        text << path.filename().string() << " is resampled once (bilinear) to " << m_info.width << "x" << m_info.height
             << " cells of " << m_info.pixelWidth;
        if (m_targetToSource != nullptr) {
            text << ", from " << NameAndCodes(sourceCrs) << " to " << NameAndCodes(targetCrs);
        }
    }
    if (m_heightFactor != 1.0) {
        text << (m_isResampled ? "; heights" : path.filename().string() + ": heights") << " are multiplied by "
             << m_heightFactor << " (" << sourceCrs.ZUnit().name << " to " << targetCrs.ZUnit().name << ")";
    }
    m_message = text.str();
    return true;
}

// The grid gdalwarp would choose (see the header), or one with the cell size
// the user gave.
bool SurfaceReader::ChooseOutputGrid(const fusion::crs::CoordTransform& sourceToTarget, std::string& error) {
    // 1. the corners of the source raster, from the inverse of its
    //    geotransform so that a rotated raster works too
    const double* inverse = m_source.GetInverseGeotransform();
    const double determinant = inverse[1] * inverse[5] - inverse[2] * inverse[4];
    const double sourceWidth = m_source.GetWidth();
    const double sourceHeight = m_source.GetHeight();
    const double cornerCol[4] = {0.0, sourceWidth, 0.0, sourceWidth};
    const double cornerRow[4] = {0.0, 0.0, sourceHeight, sourceHeight};
    double cornerX[4];
    double cornerY[4];
    for (int corner_i = 0; corner_i < 4; ++corner_i) {
        double colPart = cornerCol[corner_i] - inverse[0];
        double rowPart = cornerRow[corner_i] - inverse[3];
        cornerX[corner_i] = (inverse[5] * colPart - inverse[2] * rowPart) / determinant;
        cornerY[corner_i] = (inverse[1] * rowPart - inverse[4] * colPart) / determinant;
    }

    // 2. the extent of the raster in the output system
    double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
    bool is_extent_found = sourceToTarget.TransformExtent(
        *std::min_element(cornerX, cornerX + 4), *std::min_element(cornerY, cornerY + 4),
        *std::max_element(cornerX, cornerX + 4), *std::max_element(cornerY, cornerY + 4),
        minX, minY, maxX, maxY);
    if (!is_extent_found || !std::isfinite(minX) || !std::isfinite(maxX) || !std::isfinite(minY) || !std::isfinite(maxY)
        || maxX <= minX || maxY <= minY) {
        error = "the raster's extent could not be converted to " + NameAndCodes(m_crs);
        return false;
    }

    // 3. the cell size that keeps the number of pixels along the diagonal
    double diagonalX[2] = {cornerX[0], cornerX[3]};
    double diagonalY[2] = {cornerY[0], cornerY[3]};
    sourceToTarget.Transform(diagonalX, diagonalY, nullptr, 2, sizeof(double));
    double nativeCellSize = std::hypot(diagonalX[1] - diagonalX[0], diagonalY[1] - diagonalY[0])
                            / std::hypot(sourceWidth, sourceHeight);
    if (!std::isfinite(nativeCellSize) || nativeCellSize <= 0.0) {
        error = "no cell size could be chosen in " + NameAndCodes(m_crs) + "; give /outcellsize";
        return false;
    }

    // 4. the grid
    double cellSize = nativeCellSize;
    double numCols = std::floor((maxX - minX) / cellSize + 0.5);
    double numRows = std::floor((maxY - minY) / cellSize + 0.5);
    if (m_options.outCellSize > 0.0) {
        cellSize = m_options.outCellSize;
        minX = std::floor(minX / cellSize + 1e-6) * cellSize;
        maxY = std::ceil(maxY / cellSize - 1e-6) * cellSize;
        numCols = std::ceil((maxX - minX) / cellSize - 1e-6);
        numRows = std::ceil((maxY - minY) / cellSize - 1e-6);
        m_chunkSize = std::clamp(static_cast<int>(256.0 * nativeCellSize / cellSize), 16, 256);
    }
    if (numCols > std::numeric_limits<int>::max() || numRows > std::numeric_limits<int>::max()) {
        error = "the converted raster would have too many cells; give a larger /outcellsize";
        return false;
    }
    m_info.width = std::max(1, static_cast<int>(numCols));
    m_info.height = std::max(1, static_cast<int>(numRows));
    m_info.originX = minX;
    m_info.originY = maxY;
    m_info.pixelWidth = cellSize;
    m_info.pixelHeight = cellSize;
    SetBounds(m_info);
    return true;
}

void SurfaceReader::PrintMessages(const std::string& toolTag) const {
    if (!m_warning.empty()) {
        std::cerr << "Warning: " << m_warning << "\n";
    }
    if (!m_message.empty()) {
        std::cout << toolTag << " " << m_message << "\n";
    }
}

// Map coordinates in the output system to column and row positions in the
// source raster (0 is the outer edge of the first pixel).
void SurfaceReader::ToSourcePixels(std::vector<double>& x, std::vector<double>& y) const {
    if (m_targetToSource != nullptr) {
        m_targetToSource->Transform(x.data(), y.data(), nullptr, x.size(), sizeof(double));
    }
    const double* inverse = m_source.GetInverseGeotransform();
    for (size_t point_i = 0; point_i < x.size(); ++point_i) {
        double mapX = x[point_i];
        double mapY = y[point_i];
        x[point_i] = inverse[0] + mapX * inverse[1] + mapY * inverse[2];
        y[point_i] = inverse[3] + mapX * inverse[4] + mapY * inverse[5];
    }
}

void SurfaceReader::SourcePositionsOfRow(int colOffset, int row, int cols,
                                         std::vector<double>& sourceCol, std::vector<double>& sourceRow) const {
    const double rowY = PixelCentreY(m_info, row);

    // 1. try exact positions at every few cells, interpolated between them
    if (m_targetToSource != nullptr && cols > 4 * kNodeStep) {
        std::vector<int> nodes;
        for (int col = 0; col < cols - 1; col += kNodeStep) {
            nodes.push_back(col);
        }
        nodes.push_back(cols - 1);
        std::vector<double> nodeCol(nodes.size());
        std::vector<double> nodeRow(nodes.size(), rowY);
        for (size_t node_i = 0; node_i < nodes.size(); ++node_i) {
            nodeCol[node_i] = PixelCentreX(m_info, colOffset + nodes[node_i]);
        }
        ToSourcePixels(nodeCol, nodeRow);

        // 2. the error of interpolating over twice the step is measured at
        //    each node; the error over one step is about a quarter of it
        bool is_accurate = std::isfinite(nodeCol[0]) && std::isfinite(nodeCol.back());
        for (size_t node_i = 1; node_i + 1 < nodes.size() && is_accurate; ++node_i) {
            double weight = static_cast<double>(nodes[node_i] - nodes[node_i - 1]) / (nodes[node_i + 1] - nodes[node_i - 1]);
            double colError = nodeCol[node_i - 1] * (1.0 - weight) + nodeCol[node_i + 1] * weight - nodeCol[node_i];
            double rowError = nodeRow[node_i - 1] * (1.0 - weight) + nodeRow[node_i + 1] * weight - nodeRow[node_i];
            is_accurate = std::abs(colError) < kMaxNodeError && std::abs(rowError) < kMaxNodeError;
        }
        if (is_accurate) {
            for (size_t node_i = 0; node_i + 1 < nodes.size(); ++node_i) {
                double span = nodes[node_i + 1] - nodes[node_i];
                for (int col = nodes[node_i]; col < nodes[node_i + 1]; ++col) {
                    double weight = (col - nodes[node_i]) / span;
                    sourceCol[col] = nodeCol[node_i] * (1.0 - weight) + nodeCol[node_i + 1] * weight;
                    sourceRow[col] = nodeRow[node_i] * (1.0 - weight) + nodeRow[node_i + 1] * weight;
                }
            }
            sourceCol[cols - 1] = nodeCol.back();
            sourceRow[cols - 1] = nodeRow.back();
            return;
        }
    }

    // 3. otherwise convert every cell center
    for (int col = 0; col < cols; ++col) {
        sourceCol[col] = PixelCentreX(m_info, colOffset + col);
        sourceRow[col] = rowY;
    }
    ToSourcePixels(sourceCol, sourceRow);
}

// Reads a block of source pixels with every missing pixel set to NoData()
bool SurfaceReader::ReadSource(int colOffset, int rowOffset, int cols, int rows, std::vector<float>& values) {
    {
        std::lock_guard<std::mutex> lock(m_sourceMutex);
        if (!m_source.ReadBandWindow(m_options.band, colOffset, rowOffset, cols, rows, values)) {
            return false;
        }
    }
    const float missing = NoData();
    for (float& value : values) {
        if (!std::isfinite(value)) {
            value = missing;
        }
    }
    return true;
}

bool SurfaceReader::ResampleChunk(int colOffset, int rowOffset, int cols, int rows, float* out, size_t outStride) {
    const float missing = NoData();
    const int sourceWidth = m_source.GetWidth();
    const int sourceHeight = m_source.GetHeight();

    // 1. where each cell center falls in the source raster
    std::vector<std::vector<double>> sourceCol(rows, std::vector<double>(cols));
    std::vector<std::vector<double>> sourceRow(rows, std::vector<double>(cols));
    int firstCol = sourceWidth, lastCol = -1, firstRow = sourceHeight, lastRow = -1;
    for (int row = 0; row < rows; ++row) {
        SourcePositionsOfRow(colOffset, rowOffset + row, cols, sourceCol[row], sourceRow[row]);
        for (int col = 0; col < cols; ++col) {
            double u = sourceCol[row][col];
            double v = sourceRow[row][col];
            if (u >= 0.0 && u < sourceWidth && v >= 0.0 && v < sourceHeight) {
                firstCol = std::min(firstCol, static_cast<int>(u));
                lastCol = std::max(lastCol, static_cast<int>(u));
                firstRow = std::min(firstRow, static_cast<int>(v));
                lastRow = std::max(lastRow, static_cast<int>(v));
            }
        }
    }
    for (int row = 0; row < rows; ++row) {
        std::fill_n(out + row * outStride, cols, missing);
    }
    if (lastCol < firstCol || lastRow < firstRow) {
        return true;
    }

    // 2. the source pixels needed, with one more on each side for bilinear
    firstCol = std::max(0, firstCol - 1);
    firstRow = std::max(0, firstRow - 1);
    lastCol = std::min(sourceWidth - 1, lastCol + 1);
    lastRow = std::min(sourceHeight - 1, lastRow + 1);
    const int blockWidth = lastCol - firstCol + 1;
    std::vector<float> block;
    if (!ReadSource(firstCol, firstRow, blockWidth, lastRow - firstRow + 1, block)) {
        return false;
    }
    auto pixelAt = [&](int col, int row) {
        return block[static_cast<size_t>(row - firstRow) * blockWidth + (col - firstCol)];
    };

    // 3. bilinear value of each cell
    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < cols; ++col) {
            double u = sourceCol[row][col];
            double v = sourceRow[row][col];
            bool is_inside = u >= 0.0 && u < sourceWidth && v >= 0.0 && v < sourceHeight;
            if (!is_inside || pixelAt(static_cast<int>(u), static_cast<int>(v)) == missing) {
                continue;
            }
            int leftCol = static_cast<int>(std::floor(u - 0.5));
            int upperRow = static_cast<int>(std::floor(v - 0.5));
            double rightWeight = u - 0.5 - leftCol;
            double lowerWeight = v - 0.5 - upperRow;
            double weightSum = 0.0;
            double valueSum = 0.0;
            for (int rowStep = 0; rowStep < 2; ++rowStep) {
                for (int colStep = 0; colStep < 2; ++colStep) {
                    int pixelCol = leftCol + colStep;
                    int pixelRow = upperRow + rowStep;
                    if (pixelCol < 0 || pixelCol >= sourceWidth || pixelRow < 0 || pixelRow >= sourceHeight) {
                        continue;
                    }
                    float value = pixelAt(pixelCol, pixelRow);
                    if (value == missing) {
                        continue;
                    }
                    double weight = (colStep == 1 ? rightWeight : 1.0 - rightWeight) * (rowStep == 1 ? lowerWeight : 1.0 - lowerWeight);
                    weightSum += weight;
                    valueSum += weight * value;
                }
            }
            if (weightSum > 0.0) {
                out[row * outStride + col] = static_cast<float>(valueSum / weightSum);
            }
        }
    }
    return true;
}

bool SurfaceReader::ReadWindow(int colOffset, int rowOffset, int cols, int rows, std::vector<float>& values) {
    bool is_inside = colOffset >= 0 && rowOffset >= 0 && cols > 0 && rows > 0
                     && cols <= m_info.width - colOffset && rows <= m_info.height - rowOffset;
    if (!m_source.IsOpen() || !is_inside) {
        return false;
    }

    // 1. the values on the output grid
    if (!m_isResampled) {
        if (!ReadSource(colOffset, rowOffset, cols, rows, values)) {
            return false;
        }
    }else {
        values.assign(static_cast<size_t>(cols) * rows, NoData());
        const int chunkCols = (cols + m_chunkSize - 1) / m_chunkSize;
        const int chunkRows = (rows + m_chunkSize - 1) / m_chunkSize;
        const size_t numChunks = static_cast<size_t>(chunkCols) * chunkRows;
        std::atomic<size_t> nextChunk{0};
        std::atomic<bool> is_read_ok{true};
        auto worker = [&]() {
            for (size_t chunk_i = nextChunk.fetch_add(1); chunk_i < numChunks && is_read_ok; chunk_i = nextChunk.fetch_add(1)) {
                int chunkCol = static_cast<int>(chunk_i % chunkCols) * m_chunkSize;
                int chunkRow = static_cast<int>(chunk_i / chunkCols) * m_chunkSize;
                float* out = values.data() + static_cast<size_t>(chunkRow) * cols + chunkCol;
                if (!ResampleChunk(colOffset + chunkCol, rowOffset + chunkRow, std::min(m_chunkSize, cols - chunkCol),
                                   std::min(m_chunkSize, rows - chunkRow), out, static_cast<size_t>(cols))) {
                    is_read_ok = false;
                }
            }
        };
        size_t numThreads = std::min<size_t>(static_cast<size_t>(std::max(1, m_options.numThreads)), numChunks);
        std::vector<std::thread> threads;
        for (size_t thread_i = 1; thread_i < numThreads; ++thread_i) {
            threads.emplace_back(worker);
        }
        worker();
        for (std::thread& thread : threads) {
            thread.join();
        }
        if (!is_read_ok) {
            return false;
        }
    }

    // 2. the height unit, then /zmult and /zshift
    if (m_heightFactor != 1.0) {
        fusion::cli::ZTransform unitChange;
        unitChange.mult = m_heightFactor;
        unitChange.ApplyToRaster(values, m_info.noDataValue);
    }
    m_options.zTransform.ApplyToRaster(values, m_info.noDataValue);
    return true;
}

bool SurfaceReader::ReadAll(std::vector<float>& values) {
    return ReadWindow(0, 0, m_info.width, m_info.height, values);
}

void RegisterRasterCrsOptions(fusion::cli::ArgumentParser& parser, const std::string& secondRasterOption) {
    parser.AddOption("outcrs",
        "Coordinate system of the output, as an EPSG code such as EPSG:32610, WKT, a .prj file, or a raster or LAS file whose system to use; an input raster in another system is resampled to it once (bilinear) before anything is computed");
    parser.AddOption("incrs",
        "Coordinate system to assume for the input raster instead of the one it declares, in the same forms as /outcrs");
    parser.AddFlag("noautoz",
        "Keep heights in the unit they are stored in instead of converting them to the height unit of /outcrs (feet to meters, for example)");
    parser.AddOption("outcellsize",
        "Cell size of an input raster that is converted to /outcrs, in the horizontal units of /outcrs; left out, the raster's own resolution is kept");
    if (!secondRasterOption.empty()) {
        parser.AddOption("dtmcrs",
            "Coordinate system to assume for the /" + secondRasterOption + " raster instead of the one it declares, in the same forms as /outcrs");
    }
}

bool ReadRasterCrsOptions(const fusion::cli::ArgumentParser& parser, SurfaceReader::Options& options, std::string& error) {
    if (!fusion::cli::CrsOptions::FromParser(parser, options.crs, error)) {
        return false;
    }
    options.outCellSize = 0.0;
    if (auto cellSizeText = parser.GetOption("outcellsize")) {
        try {
            options.outCellSize = std::stod(*cellSizeText);
        } catch (const std::exception&) {
            options.outCellSize = -1.0;
        }
        if (!(options.outCellSize > 0.0)) {
            error = "/outcellsize must be a number above 0";
            return false;
        }
    }
    return true;
}

bool IsSameGrid(const RasterInfo& first, const RasterInfo& second) {
    double tolerance = 1e-6 * std::abs(first.pixelWidth);
    return first.width == second.width && first.height == second.height
           && std::abs(first.originX - second.originX) <= tolerance
           && std::abs(first.originY - second.originY) <= tolerance
           && std::abs(first.pixelWidth - second.pixelWidth) * first.width <= tolerance
           && std::abs(first.pixelHeight - second.pixelHeight) * first.height <= tolerance;
}

} // namespace fusion::raster
