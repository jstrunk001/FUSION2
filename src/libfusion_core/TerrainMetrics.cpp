// Ported from Lazuli, which derives from Lapis (https://github.com/jontkane/Lapis):
//
// Copyright (c) 2025 University of Washington. Developed in the Precision
// Forestry Cooperative by Jonathan Kane. BSD 3-clause license; the full text
// is in lazuli/LICENSE.txt and NOTICE.md.
#include "fusion/metrics/TerrainMetrics.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <stdexcept>
#include <thread>

namespace fusion::metrics {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDegreesPerRadian = 180.0 / kPi;

// Latitude is converted at every kLatitudeStep columns and interpolated
constexpr int kLatitudeStep = 32;

// Runs task(row) for every row on several threads
void ForEachRow(int rows, int numThreads, const std::function<void(int row)>& task) {
    std::atomic<int> nextRow{0};
    auto worker = [&]() {
        for (int row = nextRow.fetch_add(1); row < rows; row = nextRow.fetch_add(1)) {
            task(row);
        }
    };
    std::vector<std::thread> threads;
    for (int thread_i = 1; thread_i < std::min(numThreads, rows); ++thread_i) {
        threads.emplace_back(worker);
    }
    worker();
    for (std::thread& thread : threads) {
        thread.join();
    }
}

// Elevation change per unit of distance eastward and southward (Horn)
struct Gradient {
    double east{0.0};
    double south{0.0};

    double SlopeRadians() const { return std::atan(std::sqrt(east * east + south * south)); }

    // Clockwise from north, 0 up to 360; empty on level ground
    std::optional<double> AspectDegrees() const {
        if (east == 0.0 && south == 0.0) {
            return std::nullopt;
        }
        // atan2 gives the downhill direction counterclockwise from east
        double fromEast = std::atan2(south, -east) * kDegreesPerRadian;
        return std::fmod(450.0 - fromEast, 360.0);
    }
};

// A cell and its neighbors, numbered row by row from the upper left; z[4] is
// the cell itself
template <class T>
Gradient HornGradient(const T (&z)[9], double cellWidth, double cellHeight) {
    Gradient gradient;
    gradient.east = ((z[2] + 2 * z[5] + z[8]) - (z[0] + 2 * z[3] + z[6])) / (8.0 * cellWidth);
    gradient.south = ((z[6] + 2 * z[7] + z[8]) - (z[0] + 2 * z[1] + z[2])) / (8.0 * cellHeight);
    return gradient;
}

// The second and first derivatives of the surface through the nine cells.
// Names follow Zevenbergen and Thorne (1987).
struct CurvatureTerms {
    double D{0.0}, E{0.0}, F{0.0}, G{0.0}, H{0.0};

    CurvatureTerms(const double (&z)[9], double cellWidth, double cellHeight) {
        D = ((z[3] + z[5]) / 2.0 - z[4]) / (cellWidth * cellWidth);
        E = ((z[1] + z[7]) / 2.0 - z[4]) / (cellHeight * cellHeight);
        F = (-z[0] + z[2] + z[6] - z[8]) / (4.0 * cellWidth * cellHeight);
        G = (-z[3] + z[5]) / (2.0 * cellWidth);
        H = (z[1] - z[7]) / (2.0 * cellHeight);
    }

    bool IsLevel() const { return G == 0.0 && H == 0.0; }
    double General() const { return -200.0 * (D + E); }
    double Profile() const { return -200.0 * (D * G * G + E * H * H + F * G * H) / (G * G + H * H); }
    double Plan() const { return 200.0 * (D * H * H + E * G * G - F * G * H) / (G * G + H * H); }
};

// Latitude in radians of every cell center of one row
template <class T>
std::vector<double> RowLatitudes(const ElevationGrid<T>& grid, int row, const fusion::crs::CoordTransform& toLatLon) {
    // 1. convert a few centers along the row, always including the last
    std::vector<int> nodes;
    for (int col = 0; col < grid.cols - 1; col += kLatitudeStep) {
        nodes.push_back(col);
    }
    nodes.push_back(grid.cols - 1);
    std::vector<double> x(nodes.size());
    std::vector<double> y(nodes.size(), grid.maxY - (row + 0.5) * grid.cellHeight);
    for (size_t node_i = 0; node_i < nodes.size(); ++node_i) {
        x[node_i] = grid.minX + (nodes[node_i] + 0.5) * grid.cellWidth;
    }
    toLatLon.Transform(x.data(), y.data(), nullptr, x.size(), sizeof(double));

    // 2. interpolate between them
    std::vector<double> latitudes(grid.cols, y.back() / kDegreesPerRadian);
    for (size_t node_i = 0; node_i + 1 < nodes.size(); ++node_i) {
        for (int col = nodes[node_i]; col < nodes[node_i + 1]; ++col) {
            double weight = static_cast<double>(col - nodes[node_i]) / (nodes[node_i + 1] - nodes[node_i]);
            latitudes[col] = (y[node_i] * (1.0 - weight) + y[node_i + 1] * weight) / kDegreesPerRadian;
        }
    }
    return latitudes;
}

template <class T>
void ComputeWindowRow(const ElevationGrid<T>& grid, TerrainProduct product, const TerrainOptions& options, int row,
                      std::vector<float>& result) {
    const std::vector<T>& elevation = *grid.elevation;
    std::vector<double> latitudes;
    if (product == TerrainProduct::SolarRadiationIndex) {
        latitudes = RowLatitudes(grid, row, *options.toLatLon);
    }
    for (int col = 1; col < grid.cols - 1; ++col) {
        // 1. the nine cells; stop when one that is needed is missing
        T window[9];
        bool is_corner_missing = false;
        bool is_side_missing = false;
        for (int window_i = 0; window_i < 9; ++window_i) {
            size_t neighbor = static_cast<size_t>(row + window_i / 3 - 1) * grid.cols + (col + window_i % 3 - 1);
            window[window_i] = elevation[neighbor];
            if (window[window_i] == grid.noData) {
                bool is_corner = window_i % 2 == 0 && window_i != 4;
                (is_corner ? is_corner_missing : is_side_missing) = true;
            }
        }
        if (is_side_missing || (is_corner_missing && product != TerrainProduct::Curvature)) {
            continue;
        }

        // 2. the product
        double value = std::numeric_limits<double>::quiet_NaN();
        switch (product) {
        case TerrainProduct::Slope:
            value = HornGradient(window, grid.cellWidth, grid.cellHeight).SlopeRadians();
            value *= options.useRadians ? 1.0 : kDegreesPerRadian;
            break;
        case TerrainProduct::Aspect:
            if (auto aspect = HornGradient(window, grid.cellWidth, grid.cellHeight).AspectDegrees()) {
                value = *aspect / (options.useRadians ? kDegreesPerRadian : 1.0);
            }
            break;
        case TerrainProduct::SolarRadiationIndex: {
            Gradient gradient = HornGradient(window, grid.cellWidth, grid.cellHeight);
            if (auto aspect = gradient.AspectDegrees()) {
                double slope = gradient.SlopeRadians();
                value = 1.0 + std::cos(latitudes[col]) * std::cos(slope)
                        + std::sin(latitudes[col]) * std::sin(slope) * std::cos(kPi - *aspect / kDegreesPerRadian);
            }
            break;
        }
        default: {
            double z[9];
            std::copy(window, window + 9, z);
            if (product == TerrainProduct::TopoRuggednessIndex) {
                double squareSum = 0.0;
                for (double neighbor : z) {
                    squareSum += (neighbor - z[4]) * (neighbor - z[4]);
                }
                value = std::sqrt(squareSum);
                break;
            }
            CurvatureTerms terms(z, grid.cellWidth, grid.cellHeight);
            if (product == TerrainProduct::Curvature) {
                value = terms.General();
            }else if (!terms.IsLevel()) {
                value = product == TerrainProduct::ProfileCurvature ? terms.Profile() : terms.Plan();
            }
            break;
        }
        }
        if (std::isfinite(value)) {
            result[static_cast<size_t>(row) * grid.cols + col] = static_cast<float>(value);
        }
    }
}

template <class T>
void ComputePositionRow(const ElevationGrid<T>& grid, const std::vector<RingOffset>& ring, int row, std::vector<float>& result) {
    const std::vector<T>& elevation = *grid.elevation;
    for (int col = 0; col < grid.cols; ++col) {
        size_t cell = static_cast<size_t>(row) * grid.cols + col;
        if (elevation[cell] == grid.noData) {
            continue;
        }
        double sum = 0.0;
        size_t count = 0;
        for (const RingOffset& offset : ring) {
            int ringRow = row + offset.row;
            int ringCol = col + offset.col;
            if (ringRow < 0 || ringCol < 0 || ringRow >= grid.rows || ringCol >= grid.cols) {
                continue;
            }
            T value = elevation[static_cast<size_t>(ringRow) * grid.cols + ringCol];
            if (value != grid.noData) {
                sum += value;
                ++count;
            }
        }
        if (count > 0) {
            result[cell] = static_cast<float>(elevation[cell] - sum / static_cast<double>(count));
        }
    }
}

} // namespace

std::vector<RingOffset> RingOffsets(double cellWidth, double cellHeight, double radius) {
    const int colReach = static_cast<int>(radius / cellWidth);
    const int rowReach = static_cast<int>(radius / cellHeight);
    const double halfWidth = (cellWidth + cellHeight) / 2.0;
    const double farthest = radius + halfWidth;
    const double nearest = std::max(radius - halfWidth, 0.0);

    std::vector<RingOffset> ring;
    for (int row = -rowReach; row <= rowReach; ++row) {
        for (int col = -colReach; col <= colReach; ++col) {
            double eastward = col * cellWidth;
            double southward = row * cellHeight;
            double squaredDistance = eastward * eastward + southward * southward;
            if (squaredDistance >= nearest * nearest && squaredDistance <= farthest * farthest) {
                ring.push_back(RingOffset{row, col});
            }
        }
    }
    return ring;
}

template <class T>
std::vector<float> ComputeTerrainProduct(const ElevationGrid<T>& grid, TerrainProduct product, const TerrainOptions& options) {
    const size_t numCells = static_cast<size_t>(grid.cols) * static_cast<size_t>(grid.rows);
    if (grid.elevation == nullptr || grid.elevation->size() != numCells) {
        throw std::invalid_argument("the elevation grid does not have cols x rows values");
    }
    std::vector<float> result(numCells, options.outNoData);

    // 1. elevation itself
    if (product == TerrainProduct::MeanElevation) {
        for (size_t cell = 0; cell < numCells; ++cell) {
            if ((*grid.elevation)[cell] != grid.noData) {
                result[cell] = static_cast<float>((*grid.elevation)[cell]);
            }
        }
        return result;
    }

    // 2. topographic position, from a ring around each cell
    if (product == TerrainProduct::TopoPositionIndex) {
        if (!(options.positionRadius > 0.0)) {
            throw std::invalid_argument("topographic position needs a radius above 0");
        }
        const std::vector<RingOffset> ring = RingOffsets(grid.cellWidth, grid.cellHeight, options.positionRadius);
        ForEachRow(grid.rows, options.numThreads, [&](int row) { ComputePositionRow(grid, ring, row, result); });
        return result;
    }

    // 3. everything else, from the cell and its eight neighbors
    if (product == TerrainProduct::SolarRadiationIndex && options.toLatLon == nullptr) {
        throw std::invalid_argument("the solar radiation index needs the coordinate system of the grid");
    }
    ForEachRow(std::max(0, grid.rows - 2), options.numThreads,
               [&](int row) { ComputeWindowRow(grid, product, options, row + 1, result); });
    return result;
}

template std::vector<float> ComputeTerrainProduct<float>(const ElevationGrid<float>&, TerrainProduct, const TerrainOptions&);
template std::vector<float> ComputeTerrainProduct<double>(const ElevationGrid<double>&, TerrainProduct, const TerrainOptions&);

} // namespace fusion::metrics
