// Ported from Lazuli, which derives from Lapis (https://github.com/jontkane/Lapis):
//
// Copyright (c) 2025 University of Washington. Developed in the Precision
// Forestry Cooperative by Jonathan Kane. BSD 3-clause license; the full text
// is in lazuli/LICENSE.txt and NOTICE.md.
#ifndef FUSION_METRICS_CANOPYSURFACEMETRICS_H
#define FUSION_METRICS_CANOPYSURFACEMETRICS_H

#include "fusion/raster/CellGrid.h"

namespace fusion::metrics {

// Summaries of the canopy surface pixels inside one larger cell. hasValue is
// false when the cell holds no valid pixel. Rumple needs at least one pair of
// valid neighboring pixels, so it can be missing where the others are not.
struct CanopySurfaceSummary {
    bool hasValue{false};
    double maximum{0.0};
    double mean{0.0};
    double stdDev{0.0};   // divided by the number of pixels, not by one less

    // Surface area of the canopy divided by the flat area under it: 1 for a
    // level surface, more for a rougher one. Between each block of 2 x 2
    // pixel centers the surface is four triangles that meet at the mean of
    // the valid ones; a triangle is used when both of its pixels are valid,
    // and rumple is the mean of the triangles' area ratios. Pixels of
    // neighboring cells are not used. Heights and pixelSize must be in the
    // same unit.
    bool hasRumple{false};
    double rumple{0.0};
};

CanopySurfaceSummary SummarizeCanopySurface(const fusion::raster::CellPixels& pixels, double pixelSize);

} // namespace fusion::metrics

#endif // FUSION_METRICS_CANOPYSURFACEMETRICS_H
