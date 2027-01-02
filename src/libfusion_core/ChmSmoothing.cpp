#include "fusion/raster/ChmSmoothing.h"

#include <algorithm>
#include <cmath>

namespace fusion::raster {

std::vector<float> SmoothNodataAwareBox(const std::vector<float>& grid, int cols, int rows,
                                         int windowSize, float nodataValue) {
    if (windowSize % 2 == 0) windowSize += 1;
    int half = windowSize / 2;

    // A WxW nodata-aware mean is separable into a horizontal 1D box sum
    // followed by a vertical 1D box sum (2*W additions per cell instead of
    // W*W). Nodata cells contribute 0 to both the value sum and the
    // valid-neighbor count in each pass, so the two-pass result matches the
    // original brute-force nodata-aware average exactly: summing a WxW
    // neighborhood's valid values row-by-row-then-column-by-column gives the
    // same total as summing it in one pass, since addition is associative
    // and commutative and nodata cells are excluded identically either way.
    std::vector<double> horizSum(static_cast<size_t>(cols) * static_cast<size_t>(rows), 0.0);
    std::vector<int> horizCount(static_cast<size_t>(cols) * static_cast<size_t>(rows), 0);
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            double sum = 0.0;
            int count = 0;
            int cLo = (std::max)(0, c - half);
            int cHi = (std::min)(cols - 1, c + half);
            for (int nc = cLo; nc <= cHi; ++nc) {
                float val = grid[r * cols + nc];
                if (val != nodataValue) {
                    sum += val;
                    count++;
                }
            }
            horizSum[r * cols + c] = sum;
            horizCount[r * cols + c] = count;
        }
    }

    std::vector<float> smoothedGrid = grid;
    for (int c = 0; c < cols; ++c) {
        for (int r = 0; r < rows; ++r) {
            if (grid[r * cols + c] == nodataValue) continue;

            double sum = 0.0;
            int count = 0;
            int rLo = (std::max)(0, r - half);
            int rHi = (std::min)(rows - 1, r + half);
            for (int nr = rLo; nr <= rHi; ++nr) {
                sum += horizSum[nr * cols + c];
                count += horizCount[nr * cols + c];
            }
            if (count > 0) {
                smoothedGrid[r * cols + c] = static_cast<float>(sum / count);
            }
        }
    }

    return smoothedGrid;
}

std::vector<float> FillCanopyHoles(const std::vector<float>& grid, int cols, int rows,
                                    int neighborsNeeded, double lookDistanceCells,
                                    float nodataValue) {
    // 1. Validate inputs and convert search distance to cardinal/diagonal cell counts.
    const size_t cellCount = static_cast<size_t>((std::max)(0, cols)) * static_cast<size_t>((std::max)(0, rows));
    if (cols <= 0 || rows <= 0 || lookDistanceCells <= 0.0 || !std::isfinite(lookDistanceCells)
        || grid.size() != cellCount) {
        return grid;
    }

    const int clampedNeighbors = std::clamp(neighborsNeeded, 1, 8);
    const int maxMisses = 8 - clampedNeighbors;
    const double sqrtTwo = std::sqrt(2.0);
    const int cardinalDist = static_cast<int>(std::floor(lookDistanceCells));
    const int diagonalDist = static_cast<int>(std::floor(lookDistanceCells / sqrtTwo));
    if (cardinalDist < 1) {
        return grid;
    }

    // 2. Search 8 directions (4 cardinal, then 4 diagonal) around each missing cell.
    // Adapted from Lazuli/Lapis (University of Washington) FillCsm.
    constexpr int kRowDir[8] = {0, 0, 1, -1, 1, 1, -1, -1};
    constexpr int kColDir[8] = {1, -1, 0, 0, 1, -1, 1, -1};

    std::vector<float> out = grid;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            const size_t idx = static_cast<size_t>(r) * cols + c;
            if (grid[idx] != nodataValue) continue;

            int misses = 0;
            bool skipCell = false;
            double numerator = 0.0;
            double denominator = 0.0;

            for (int dir = 0; dir < 8; ++dir) {
                const bool isDiagonal = dir >= 4;
                const int maxStep = isDiagonal ? diagonalDist : cardinalDist;
                const double stepScale = isDiagonal ? sqrtTwo : 1.0;

                bool missed = true;
                for (int d = 1; d <= maxStep; ++d) {
                    const int nr = r + d * kRowDir[dir];
                    const int nc = c + d * kColDir[dir];
                    if (nr < 0 || nc < 0 || nr >= rows || nc >= cols) {
                        // Grid edge counts as bounded (not a miss), contributing no weight.
                        missed = false;
                        break;
                    }
                    const float neighborVal = grid[static_cast<size_t>(nr) * cols + nc];
                    if (neighborVal == nodataValue) continue;

                    const double weight = 1.0 / (stepScale * static_cast<double>(d));
                    numerator += weight * static_cast<double>(neighborVal);
                    denominator += weight;
                    missed = false;
                    break;
                }

                if (missed) {
                    ++misses;
                    if (misses > maxMisses) {
                        skipCell = true;
                        break;
                    }
                }
            }

            // Guard against denominator == 0 (e.g., small all-nodata grids where
            // every direction reaches the grid boundary without finding data).
            if (!skipCell && denominator > 0.0) {
                out[idx] = static_cast<float>(numerator / denominator);
            }
        }
    }

    return out;
}

std::vector<float> SmoothAndFillCanopy(const std::vector<float>& grid, int cols, int rows,
                                        int windowSize, int neighborsNeeded,
                                        double lookDistanceCells, float nodataValue) {
    const bool doSmooth = windowSize >= 3;
    const bool doFill = lookDistanceCells > 0.0 && std::isfinite(lookDistanceCells);
    if (!doSmooth && !doFill) {
        return grid;
    }
    if (!doSmooth) {
        return FillCanopyHoles(grid, cols, rows, neighborsNeeded, lookDistanceCells, nodataValue);
    }
    if (!doFill) {
        return SmoothNodataAwareBox(grid, cols, rows, windowSize, nodataValue);
    }

    // Both passes read from the original grid so smoothed values do not feed
    // hole filling and filled values do not feed smoothing (Lazuli SmoothAndFill).
    const std::vector<float> smoothed = SmoothNodataAwareBox(grid, cols, rows, windowSize, nodataValue);
    const std::vector<float> filled = FillCanopyHoles(grid, cols, rows, neighborsNeeded, lookDistanceCells, nodataValue);
    std::vector<float> out = grid;
    for (size_t i = 0; i < grid.size(); ++i) {
        out[i] = (grid[i] != nodataValue) ? smoothed[i] : filled[i];
    }
    return out;
}

} // namespace fusion::raster
