#include "fusion/metrics/CanopySurfaceMetrics.h"
#include "test_assert.h"

#include <cmath>
#include <iostream>
#include <vector>

int RunCanopySurfaceMetricsTests() {
    int failures = 0;
    std::cout << "CanopySurfaceMetrics tests\n";
    const float missing = -9999.0f;

    auto summarize = [&](const std::vector<float>& values, int cols, int rows, double pixelSize) {
        fusion::raster::CellPixels pixels;
        pixels.first = values.data();
        pixels.rowStride = static_cast<size_t>(cols);
        pixels.cols = cols;
        pixels.rows = rows;
        pixels.noData = missing;
        return fusion::metrics::SummarizeCanopySurface(pixels, pixelSize);
    };
    auto isClose = [](double value, double expected) { return std::abs(value - expected) < 1e-6; };

    //1. a level canopy has a rumple of 1 at any pixel size
    for (double pixelSize : {0.5, 1.0, 2.0, 3.0}) {
        auto level = summarize(std::vector<float>(25, 20.0f), 5, 5, pixelSize);
        CHECK(level.hasValue && level.hasRumple, failures);
        CHECK(isClose(level.maximum, 20.0) && isClose(level.mean, 20.0) && isClose(level.stdDev, 0.0), failures);
        CHECK(isClose(level.rumple, 1.0), failures);
    }

    //2. a tilted plane rising 0.75 per unit: area ratio sqrt(1 + 0.75^2) = 1.25
    std::vector<float> plane(36);
    for (int row = 0; row < 6; ++row) {
        for (int col = 0; col < 6; ++col) {
            plane[row * 6 + col] = static_cast<float>(1.5 * col);
        }
    }
    CHECK(isClose(summarize(plane, 6, 6, 2.0).rumple, 1.25), failures);

    //3. 1, 2, 3, 4: mean 2.5 and standard deviation sqrt(1.25), divided by the count
    auto four = summarize({1.0f, 2.0f, 3.0f, 4.0f}, 2, 2, 1.0);
    CHECK(isClose(four.maximum, 4.0) && isClose(four.mean, 2.5) && isClose(four.stdDev, std::sqrt(1.25)), failures);

    //4. missing pixels are left out; no valid pixel means no value; a single
    //   pixel has no rumple; negative heights keep their maximum
    auto partial = summarize({missing, 5.0f, 5.0f, missing}, 2, 2, 1.0);
    CHECK(partial.hasValue && isClose(partial.mean, 5.0) && !partial.hasRumple, failures);
    auto threeValid = summarize({5.0f, 5.0f, 5.0f, missing}, 2, 2, 1.0);
    CHECK(threeValid.hasRumple && isClose(threeValid.rumple, 1.0), failures);
    CHECK(!summarize({missing, missing, missing, missing}, 2, 2, 1.0).hasValue, failures);
    auto single = summarize({-3.0f}, 1, 1, 1.0);
    CHECK(single.hasValue && !single.hasRumple && isClose(single.maximum, -3.0), failures);

    std::cout << (failures == 0 ? "  OK\n" : "  FAILED\n");
    return failures;
}
