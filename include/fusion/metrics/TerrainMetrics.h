// Ported from Lazuli, which derives from Lapis (https://github.com/jontkane/Lapis):
//
// Copyright (c) 2025 University of Washington. Developed in the Precision
// Forestry Cooperative by Jonathan Kane. BSD 3-clause license; the full text
// is in lazuli/LICENSE.txt and NOTICE.md.
#ifndef FUSION_METRICS_TERRAINMETRICS_H
#define FUSION_METRICS_TERRAINMETRICS_H

#include "fusion/crs/CoordTransform.h"

#include <string>
#include <vector>

// Terrain products computed from a grid of ground elevations: slope, aspect,
// curvatures, solar radiation index, ruggedness, and topographic position.
//
// Elevations and cell sizes must be in the same unit. Every product but
// topographic position looks at the cell and its eight neighbors, and is
// missing when any of the nine is missing or off the grid (general curvature
// needs only the cell and its four side neighbors, but still the full window
// on the grid).

namespace fusion::metrics {

enum class TerrainProduct {
    MeanElevation,

    // Steepness from Horn's weighted differences; 0 is level.
    Slope,

    // The direction the slope faces, clockwise from north. Missing on
    // exactly level ground, which faces nowhere.
    Aspect,

    // Zevenbergen and Thorne curvatures, 100 / elevation unit. General and
    // profile curvature (along the slope) are positive on convex ground;
    // plan curvature (across the slope) is positive on hollows that gather
    // water. Profile and plan are missing where the ground is level.
    Curvature,
    ProfileCurvature,
    PlanCurvature,

    // 1 + cos(latitude) cos(slope) + sin(latitude) sin(slope) cos(180 deg -
    // aspect), from 0 (little sun) to 2. Missing where aspect is.
    SolarRadiationIndex,

    // Square root of the summed squared differences between the cell and its
    // eight neighbors, in elevation units.
    TopoRuggednessIndex,

    // The cell minus the mean of the valid cells in a ring around it: those
    // whose distance is within one cell size of the radius. In elevation
    // units; positive on ridges and negative in valleys. Needs only one
    // valid cell in the ring, so it has values up to the edge of the grid.
    TopoPositionIndex
};

// A grid of elevations. Row 0 is the northern row. T is float for a raster
// used as stored and double for cell means.
template <class T>
struct ElevationGrid {
    const std::vector<T>* elevation{nullptr};
    int cols{0};
    int rows{0};
    double minX{0.0};
    double maxY{0.0};
    double cellWidth{1.0};
    double cellHeight{1.0};
    T noData{static_cast<T>(-9999)};
};

struct TerrainOptions {
    bool useRadians{false};          // slope and aspect
    double positionRadius{0.0};      // TopoPositionIndex, in cell size units
    float outNoData{-9999.0f};
    int numThreads{1};

    // SolarRadiationIndex: from the grid's system to EPSG:4326
    const fusion::crs::CoordTransform* toLatLon{nullptr};
};

// Computes one product for every cell. Throws std::invalid_argument when an
// option the product needs is missing. Memory: 4 bytes per cell for the
// result; the elevations are read in place.
template <class T>
std::vector<float> ComputeTerrainProduct(const ElevationGrid<T>& grid, TerrainProduct product, const TerrainOptions& options);

// The cells of the topographic position ring, as steps from the center.
struct RingOffset {
    int row{0};
    int col{0};
};
std::vector<RingOffset> RingOffsets(double cellWidth, double cellHeight, double radius);

} // namespace fusion::metrics

#endif // FUSION_METRICS_TERRAINMETRICS_H
