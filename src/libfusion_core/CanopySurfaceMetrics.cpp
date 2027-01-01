// Ported from Lazuli, which derives from Lapis (https://github.com/jontkane/Lapis):
//
// Copyright (c) 2025 University of Washington. Developed in the Precision
// Forestry Cooperative by Jonathan Kane. BSD 3-clause license; the full text
// is in lazuli/LICENSE.txt and NOTICE.md.
#include "fusion/metrics/CanopySurfaceMetrics.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace fusion::metrics {

CanopySurfaceSummary SummarizeCanopySurface(const fusion::raster::CellPixels& pixels, double pixelSize) {
    CanopySurfaceSummary summary;

    // 1. maximum and mean of the valid pixels
    double sum = 0.0;
    double maximum = std::numeric_limits<double>::lowest();
    size_t count = 0;
    for (int row = 0; row < pixels.rows; ++row) {
        for (int col = 0; col < pixels.cols; ++col) {
            float value = pixels.At(row, col);
            if (!pixels.IsMissing(value)) {
                sum += value;
                maximum = std::max(maximum, static_cast<double>(value));
                ++count;
            }
        }
    }
    if (count == 0) {
        return summary;
    }
    summary.hasValue = true;
    summary.maximum = maximum;
    summary.mean = sum / static_cast<double>(count);

    // 2. standard deviation around that mean
    double squareSum = 0.0;
    for (int row = 0; row < pixels.rows; ++row) {
        for (int col = 0; col < pixels.cols; ++col) {
            float value = pixels.At(row, col);
            if (!pixels.IsMissing(value)) {
                double difference = value - summary.mean;
                squareSum += difference * difference;
            }
        }
    }
    summary.stdDev = std::sqrt(squareSum / static_cast<double>(count));

    // 3. rumple: the area ratio of each triangle between two neighboring
    //    pixel centers and the middle of their 2 x 2 block
    double ratioSum = 0.0;
    size_t numTriangles = 0;
    for (int row = 1; row < pixels.rows; ++row) {
        for (int col = 1; col < pixels.cols; ++col) {
            const float upperLeft = pixels.At(row - 1, col - 1);
            const float upperRight = pixels.At(row - 1, col);
            const float lowerLeft = pixels.At(row, col - 1);
            const float lowerRight = pixels.At(row, col);

            double blockSum = 0.0;
            int blockCount = 0;
            for (float value : {upperLeft, upperRight, lowerLeft, lowerRight}) {
                if (!pixels.IsMissing(value)) {
                    blockSum += value;
                    ++blockCount;
                }
            }
            if (blockCount == 0) {
                continue;
            }
            const double middle = blockSum / blockCount;

            auto addTriangle = [&](float first, float second) {
                if (pixels.IsMissing(first) || pixels.IsMissing(second)) {
                    return;
                }
                double longDifference = static_cast<double>(first) - second;
                double middleDifference = first - middle;
                // 0.25 * pixelSize^2 * ratio^2, from the cross product of two
                // sides of the triangle
                double scaled = 0.25 * pixelSize * pixelSize + 0.5 * longDifference * longDifference
                                + middleDifference * middleDifference - longDifference * middleDifference;
                ratioSum += 2.0 / pixelSize * std::sqrt(scaled);
                ++numTriangles;
            };
            addTriangle(lowerLeft, upperLeft);
            addTriangle(lowerLeft, lowerRight);
            addTriangle(upperLeft, upperRight);
            addTriangle(upperRight, lowerRight);
        }
    }
    if (numTriangles > 0) {
        summary.hasRumple = true;
        summary.rumple = ratioSum / static_cast<double>(numTriangles);
    }
    return summary;
}

} // namespace fusion::metrics
