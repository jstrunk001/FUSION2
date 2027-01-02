#include "fusion/raster/ChmSmoothing.h"
#include "test_assert.h"

#include <cmath>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

constexpr float kNodata = -9999.0f;

// The independent reference implementation the fast separable version is
// checked against: a plain WxW neighborhood scan per cell, O(W^2) per cell,
// deliberately written apart from ChmSmoothing.cpp's own two-pass logic so a
// bug shared by both implementations wouldn't hide behind a passing test.
std::vector<float> BruteForceSmooth(const std::vector<float>& grid, int cols, int rows,
                                     int windowSize, float nodataValue) {
    int half = windowSize / 2;
    std::vector<float> out = grid;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            if (grid[r * cols + c] == nodataValue) continue;
            double sum = 0.0;
            int count = 0;
            for (int nr = (std::max)(0, r - half); nr <= (std::min)(rows - 1, r + half); ++nr) {
                for (int nc = (std::max)(0, c - half); nc <= (std::min)(cols - 1, c + half); ++nc) {
                    float val = grid[nr * cols + nc];
                    if (val != nodataValue) {
                        sum += val;
                        count++;
                    }
                }
            }
            if (count > 0) out[r * cols + c] = static_cast<float>(sum / count);
        }
    }
    return out;
}

bool GridsMatch(const std::vector<float>& a, const std::vector<float>& b, int& failures) {
    if (a.size() != b.size()) { ++failures; return false; }
    bool ok = true;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::abs(a[i] - b[i]) > 1e-4f) {
            ok = false;
        }
    }
    return ok;
}

} // namespace

// ChmSmoothing::SmoothNodataAwareBox replaced canopymodel's original
// brute-force WxW neighborhood scan with a separable two-pass box sum for
// speed (O(W) instead of O(W^2) per cell). These checks pin down the claim
// the rewrite's commit message makes: that the separable version's output is
// numerically identical to the brute-force average it replaced, across
// window sizes, a scattered-nodata field, and the grid-boundary edge cases
// where a window gets clipped.
int RunChmSmoothingTests() {
    int failures = 0;
    std::cout << "ChmSmoothing tests\n";

    // A uniform grid smooths to itself regardless of window size.
    {
        int cols = 10, rows = 10;
        std::vector<float> grid(cols * rows, 5.0f);
        auto smoothed = fusion::raster::SmoothNodataAwareBox(grid, cols, rows, 5, kNodata);
        for (float v : smoothed) CHECK(std::abs(v - 5.0f) < 1e-5f, failures);
    }

    // A single non-nodata spike in an otherwise-nodata grid: matches the
    // brute-force reference, and stays untouched outside the window radius.
    {
        int cols = 9, rows = 9;
        std::vector<float> grid(cols * rows, kNodata);
        grid[4 * cols + 4] = 100.0f; // center cell
        auto fast = fusion::raster::SmoothNodataAwareBox(grid, cols, rows, 3, kNodata);
        auto brute = BruteForceSmooth(grid, cols, rows, 3, kNodata);
        CHECK(GridsMatch(fast, brute, failures), failures);
        CHECK(fast[0] == kNodata, failures); // corner, untouched (was nodata, stays nodata)
        CHECK(std::abs(fast[4 * cols + 4] - 100.0f) < 1e-4f, failures); // only valid cell in its own window
    }

    // Randomized grid with ~20% scattered nodata cells, checked against the
    // brute-force reference across several window sizes, including window
    // sizes larger than the grid (exercises the clipped-window edge case at
    // every cell, not just the border).
    {
        int cols = 23, rows = 17;
        std::mt19937 rng(42);
        std::uniform_real_distribution<float> valDist(0.0f, 50.0f);
        std::uniform_real_distribution<float> nodataDist(0.0f, 1.0f);
        std::vector<float> grid(cols * rows);
        for (auto& v : grid) {
            v = (nodataDist(rng) < 0.2f) ? kNodata : valDist(rng);
        }

        for (int window : {3, 5, 11, 31}) { // 31 > both grid dimensions
            auto fast = fusion::raster::SmoothNodataAwareBox(grid, cols, rows, window, kNodata);
            auto brute = BruteForceSmooth(grid, cols, rows, window, kNodata);
            CHECK(GridsMatch(fast, brute, failures), failures);
        }
    }

    // An even window size is bumped to the next odd size, same as
    // canopymodel's own /smooth: handling, and still matches the brute-force
    // reference computed with that same bumped-odd size.
    {
        int cols = 12, rows = 12;
        std::mt19937 rng(7);
        std::uniform_real_distribution<float> valDist(0.0f, 10.0f);
        std::vector<float> grid(cols * rows);
        for (auto& v : grid) v = valDist(rng);

        auto fast = fusion::raster::SmoothNodataAwareBox(grid, cols, rows, 4, kNodata);
        auto brute = BruteForceSmooth(grid, cols, rows, 5, kNodata); // 4 -> 5
        CHECK(GridsMatch(fast, brute, failures), failures);
    }

    // An all-nodata grid stays all-nodata -- no divide-by-zero, no cell
    // gains a value it never had.
    {
        int cols = 5, rows = 5;
        std::vector<float> grid(cols * rows, kNodata);
        auto smoothed = fusion::raster::SmoothNodataAwareBox(grid, cols, rows, 3, kNodata);
        for (float v : smoothed) CHECK(v == kNodata, failures);
    }

    // FillCanopyHoles: single hole surrounded by 8 valid cells matches exact
    // 8-direction IDW weighting (cardinals at distance 1, diagonals at sqrt(2)).
    {
        int cols = 3, rows = 3;
        std::vector<float> grid = {
            10.0f, 20.0f, 30.0f,
            40.0f, kNodata, 50.0f,
            60.0f, 70.0f, 80.0f
        };
        auto filled = fusion::raster::FillCanopyHoles(grid, cols, rows, 6, 3.0, kNodata);
        const double invSqrt2 = 1.0 / std::sqrt(2.0);
        const double expected = (20.0 + 40.0 + 50.0 + 70.0 + invSqrt2 * (10.0 + 30.0 + 60.0 + 80.0))
                              / (4.0 + 4.0 * invSqrt2);
        CHECK(std::abs(filled[4] - static_cast<float>(expected)) < 1e-4f, failures);
        // Valid neighbors are copied unchanged.
        for (int i = 0; i < 9; ++i) {
            if (i != 4) CHECK(filled[i] == grid[i], failures);
        }
    }

    // FillCanopyHoles: edge hole (out-of-bounds directions count as bounded,
    // not misses, and contribute zero weight).
    {
        int cols = 3, rows = 3;
        std::vector<float> grid = {
            kNodata, 10.0f, 10.0f,
            20.0f, 30.0f, 10.0f,
            10.0f, 10.0f, 10.0f
        };
        auto filled = fusion::raster::FillCanopyHoles(grid, cols, rows, 8, 2.0, kNodata);
        const double invSqrt2 = 1.0 / std::sqrt(2.0);
        const double expected = (10.0 + 20.0 + invSqrt2 * 30.0) / (2.0 + invSqrt2);
        CHECK(filled[0] != kNodata, failures);
        CHECK(std::abs(filled[0] - static_cast<float>(expected)) < 1e-4f, failures);
    }

    // FillCanopyHoles: large interior gap beyond lookDistance stays nodata.
    {
        int cols = 15, rows = 15;
        std::vector<float> grid(cols * rows, 12.0f);
        for (int r = 4; r <= 10; ++r) {
            for (int c = 4; c <= 10; ++c) {
                grid[r * cols + c] = kNodata;
            }
        }
        auto filled = fusion::raster::FillCanopyHoles(grid, cols, rows, 6, 2.0, kNodata);
        CHECK(filled[7 * cols + 7] == kNodata, failures);
    }

    // FillCanopyHoles: small all-nodata grid stays all nodata with no NaN
    // (guards against divide-by-zero when every ray hits the raster edge).
    {
        int cols = 3, rows = 3;
        std::vector<float> grid(cols * rows, kNodata);
        auto filled = fusion::raster::FillCanopyHoles(grid, cols, rows, 1, 5.0, kNodata);
        for (float v : filled) {
            CHECK(!std::isnan(v), failures);
            CHECK(v == kNodata, failures);
        }
    }

    // FillCanopyHoles: reflection symmetry and monotonicity in lookDistance /
    // neighborsNeeded.
    {
        int cols = 20, rows = 16;
        std::mt19937 rng(123);
        std::uniform_real_distribution<float> valDist(2.0f, 35.0f);
        std::uniform_real_distribution<float> holeDist(0.0f, 1.0f);
        std::vector<float> grid(cols * rows);
        for (auto& v : grid) v = (holeDist(rng) < 0.25f) ? kNodata : valDist(rng);

        std::vector<float> flipped(cols * rows);
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                flipped[r * cols + (cols - 1 - c)] = grid[r * cols + c];
            }
        }

        auto fill3_6 = fusion::raster::FillCanopyHoles(grid, cols, rows, 6, 3.0, kNodata);
        auto fill6_6 = fusion::raster::FillCanopyHoles(grid, cols, rows, 6, 6.0, kNodata);
        auto fill3_4 = fusion::raster::FillCanopyHoles(grid, cols, rows, 4, 3.0, kNodata);
        auto fillFlip = fusion::raster::FillCanopyHoles(flipped, cols, rows, 6, 3.0, kNodata);

        int count3_6 = 0, count6_6 = 0, count3_4 = 0;
        for (size_t i = 0; i < grid.size(); ++i) {
            if (grid[i] == kNodata) {
                if (fill3_6[i] != kNodata) ++count3_6;
                if (fill6_6[i] != kNodata) ++count6_6;
                if (fill3_4[i] != kNodata) ++count3_4;
            }
        }
        CHECK(count6_6 >= count3_6, failures);
        CHECK(count3_4 >= count3_6, failures);

        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const float a = fill3_6[r * cols + c];
                const float b = fillFlip[r * cols + (cols - 1 - c)];
                if (a == kNodata) {
                    CHECK(b == kNodata, failures);
                } else {
                    CHECK(std::abs(a - b) < 1e-4f, failures);
                }
            }
        }
    }

    // SmoothAndFillCanopy: valid cells match SmoothNodataAwareBox(original) and
    // nodata cells match FillCanopyHoles(original), with no cross-talk.
    {
        int cols = 14, rows = 14;
        std::mt19937 rng(99);
        std::uniform_real_distribution<float> valDist(5.0f, 30.0f);
        std::uniform_real_distribution<float> holeDist(0.0f, 1.0f);
        std::vector<float> grid(cols * rows);
        for (auto& v : grid) v = (holeDist(rng) < 0.2f) ? kNodata : valDist(rng);

        auto smoothOnly = fusion::raster::SmoothNodataAwareBox(grid, cols, rows, 3, kNodata);
        auto fillOnly = fusion::raster::FillCanopyHoles(grid, cols, rows, 6, 5.0, kNodata);
        auto combined = fusion::raster::SmoothAndFillCanopy(grid, cols, rows, 3, 6, 5.0, kNodata);

        for (size_t i = 0; i < grid.size(); ++i) {
            if (grid[i] != kNodata) {
                CHECK(std::abs(combined[i] - smoothOnly[i]) < 1e-6f, failures);
            } else {
                CHECK(std::abs(combined[i] - fillOnly[i]) < 1e-6f, failures);
            }
        }
    }

    std::cout << (failures == 0 ? "  all passed\n" : ("  " + std::to_string(failures) + " failure(s)\n"));
    return failures;
}
