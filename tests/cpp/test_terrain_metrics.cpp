#include "fusion/metrics/TerrainMetrics.h"
#include "test_assert.h"

#include <cmath>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace {

using fusion::metrics::ComputeTerrainProduct;
using fusion::metrics::ElevationGrid;
using fusion::metrics::TerrainOptions;
using fusion::metrics::TerrainProduct;

constexpr double kPi = 3.14159265358979323846;
constexpr int kSize = 21;
constexpr double kCell = 2.0;

// Elevations from a function of distance east and north of the middle cell
std::vector<double> Surface(const std::function<double(double east, double north)>& height) {
    std::vector<double> elevation(kSize * kSize);
    for (int row = 0; row < kSize; ++row) {
        for (int col = 0; col < kSize; ++col) {
            elevation[row * kSize + col] = height((col - kSize / 2) * kCell, (kSize / 2 - row) * kCell);
        }
    }
    return elevation;
}

ElevationGrid<double> GridOf(const std::vector<double>& elevation) {
    ElevationGrid<double> grid;
    grid.elevation = &elevation;
    grid.cols = kSize;
    grid.rows = kSize;
    grid.minX = 500000.0;
    grid.maxY = 5000000.0;
    grid.cellWidth = kCell;
    grid.cellHeight = kCell;
    return grid;
}

// The value at a cell given by its distance from the middle
float ValueAt(const std::vector<float>& values, double east, double north) {
    int col = kSize / 2 + static_cast<int>(std::lround(east / kCell));
    int row = kSize / 2 - static_cast<int>(std::lround(north / kCell));
    return values[row * kSize + col];
}

bool IsClose(double value, double expected, double tolerance = 1e-4) {
    return std::abs(value - expected) < tolerance;
}

} // namespace

int RunTerrainMetricsTests() {
    int failures = 0;
    std::cout << "TerrainMetrics tests\n";
    TerrainOptions options;
    options.numThreads = 3;

    {
        //1. planes facing the eight compass directions, rising 1 in 2
        for (int direction = 0; direction < 8; ++direction) {
            double facing = direction * kPi / 4.0;
            std::vector<double> elevation = Surface([&](double east, double north) {
                return 1000.0 - 0.5 * (east * std::sin(facing) + north * std::cos(facing));
            });
            ElevationGrid<double> grid = GridOf(elevation);
            float slope = ValueAt(ComputeTerrainProduct(grid, TerrainProduct::Slope, options), 0, 0);
            float aspect = ValueAt(ComputeTerrainProduct(grid, TerrainProduct::Aspect, options), 0, 0);
            CHECK(IsClose(slope, std::atan(0.5) * 180.0 / kPi), failures);
            CHECK(IsClose(std::remainder(aspect - direction * 45.0, 360.0), 0.0), failures);
            CHECK(aspect >= 0.0f && aspect <= 360.0f, failures);
            CHECK(IsClose(ValueAt(ComputeTerrainProduct(grid, TerrainProduct::Curvature, options), 0, 0), 0.0), failures);
        }
    }

    {
        //2. radians, and the outer edge is missing
        std::vector<double> elevation = Surface([](double east, double) { return east; });
        ElevationGrid<double> grid = GridOf(elevation);
        TerrainOptions radians = options;
        radians.useRadians = true;
        std::vector<float> slope = ComputeTerrainProduct(grid, TerrainProduct::Slope, radians);
        std::vector<float> aspect = ComputeTerrainProduct(grid, TerrainProduct::Aspect, radians);
        CHECK(IsClose(ValueAt(slope, 0, 0), kPi / 4.0), failures);
        CHECK(IsClose(ValueAt(aspect, 0, 0), 1.5 * kPi), failures);
        bool is_edge_missing = true;
        for (int i = 0; i < kSize; ++i) {
            is_edge_missing = is_edge_missing && slope[i] == -9999.0f && slope[i * kSize] == -9999.0f
                              && slope[i * kSize + kSize - 1] == -9999.0f && slope[(kSize - 1) * kSize + i] == -9999.0f;
        }
        CHECK(is_edge_missing, failures);

        //3. ruggedness of a plane rising 1 per unit east: six neighbors differ by 2
        CHECK(IsClose(ValueAt(ComputeTerrainProduct(grid, TerrainProduct::TopoRuggednessIndex, options), 0, 0),
                      std::sqrt(6.0 * 4.0)), failures);
    }

    {
        //4. level ground: no direction, so aspect, solar index and the
        //   directional curvatures are missing; the others are 0
        std::vector<double> elevation(kSize * kSize, 250.0);
        ElevationGrid<double> grid = GridOf(elevation);
        std::string error;
        fusion::crs::CoordRef utm = fusion::crs::CoordRef::FromText("EPSG:32610", error);
        fusion::crs::CoordRef latLon = fusion::crs::CoordRef::FromText("EPSG:4326", error);
        TerrainOptions withLatitude = options;
        withLatitude.toLatLon = &fusion::crs::CoordTransform::Get(utm, latLon);
        withLatitude.positionRadius = 6.0;
        for (TerrainProduct product : {TerrainProduct::Aspect, TerrainProduct::SolarRadiationIndex,
                                       TerrainProduct::ProfileCurvature, TerrainProduct::PlanCurvature}) {
            CHECK(ValueAt(ComputeTerrainProduct(grid, product, withLatitude), 0, 0) == -9999.0f, failures);
        }
        for (TerrainProduct product : {TerrainProduct::Slope, TerrainProduct::Curvature,
                                       TerrainProduct::TopoRuggednessIndex, TerrainProduct::TopoPositionIndex}) {
            CHECK(ValueAt(ComputeTerrainProduct(grid, product, withLatitude), 0, 0) == 0.0f, failures);
        }
        CHECK(ValueAt(ComputeTerrainProduct(grid, TerrainProduct::MeanElevation, withLatitude), 0, 0) == 250.0f, failures);

        //5. solar index at 45.15 degrees north on slopes of 30 degrees facing
        //   south and north, against the formula
        double latitude = 0.0;
        {
            double x = 500000.0 + 10.5 * kCell;
            double y = 5000000.0 - 10.5 * kCell;
            withLatitude.toLatLon->Transform(&x, &y, nullptr, 1, sizeof(double));
            latitude = y * kPi / 180.0;
        }
        CHECK(IsClose(latitude * 180.0 / kPi, 45.15, 0.05), failures);
        double rise = std::tan(kPi / 6.0);
        std::vector<double> facingSouth = Surface([&](double, double north) { return rise * north; });
        std::vector<double> facingNorth = Surface([&](double, double north) { return -rise * north; });
        float sunny = ValueAt(ComputeTerrainProduct(GridOf(facingSouth), TerrainProduct::SolarRadiationIndex, withLatitude), 0, 0);
        float shady = ValueAt(ComputeTerrainProduct(GridOf(facingNorth), TerrainProduct::SolarRadiationIndex, withLatitude), 0, 0);
        CHECK(IsClose(sunny, 1.0 + std::cos(latitude - kPi / 6.0)), failures);
        CHECK(IsClose(shady, 1.0 + std::cos(latitude + kPi / 6.0)), failures);
    }

    {
        //6. a bowl-shaped hill, height = -(x^2 + y^2) / 100: both second
        //   derivatives are -0.02, so D = E = -0.01 everywhere
        std::vector<double> elevation = Surface([](double east, double north) { return -(east * east + north * north) / 100.0; });
        ElevationGrid<double> grid = GridOf(elevation);
        CHECK(IsClose(ValueAt(ComputeTerrainProduct(grid, TerrainProduct::Curvature, options), 6, 4), 4.0), failures);
        CHECK(IsClose(ValueAt(ComputeTerrainProduct(grid, TerrainProduct::ProfileCurvature, options), 6, 4), 2.0), failures);
        CHECK(IsClose(ValueAt(ComputeTerrainProduct(grid, TerrainProduct::PlanCurvature, options), 6, 4), -2.0), failures);
        CHECK(ValueAt(ComputeTerrainProduct(grid, TerrainProduct::PlanCurvature, options), 0, 0) == -9999.0f, failures);

        //7. a ridge curved only across its slope direction (height = -x^2 / 100 + y):
        //   on the crest the slope runs along y, so profile is 0 and plan is not
        std::vector<double> ridge = Surface([](double east, double north) { return -east * east / 100.0 + north; });
        CHECK(IsClose(ValueAt(ComputeTerrainProduct(GridOf(ridge), TerrainProduct::ProfileCurvature, options), 0, 4), 0.0), failures);
        CHECK(IsClose(ValueAt(ComputeTerrainProduct(GridOf(ridge), TerrainProduct::PlanCurvature, options), 0, 4), -2.0), failures);

        //8. a twisted surface, height = x y / 50, checks the cross term: at
        //   (4, 4) F = 0.02 in size, G = H, so profile = plan in size
        std::vector<double> twist = Surface([](double east, double north) { return east * north / 50.0; });
        float profile = ValueAt(ComputeTerrainProduct(GridOf(twist), TerrainProduct::ProfileCurvature, options), 4, 4);
        float plan = ValueAt(ComputeTerrainProduct(GridOf(twist), TerrainProduct::PlanCurvature, options), 4, 4);
        CHECK(IsClose(profile, -2.0), failures);
        CHECK(IsClose(plan, -2.0), failures);
    }

    {
        //9. topographic position: a 10 m spike on level ground, its ring, and the edge
        std::vector<double> elevation(kSize * kSize, 100.0);
        elevation[(kSize / 2) * kSize + kSize / 2] = 110.0;
        ElevationGrid<double> grid = GridOf(elevation);
        TerrainOptions position = options;
        position.positionRadius = 6.0;
        std::vector<float> values = ComputeTerrainProduct(grid, TerrainProduct::TopoPositionIndex, position);
        size_t ringSize = fusion::metrics::RingOffsets(kCell, kCell, 6.0).size();
        CHECK(ValueAt(values, 0, 0) == 10.0f, failures);
        CHECK(IsClose(ValueAt(values, 6, 0), -10.0 / ringSize), failures);
        CHECK(ValueAt(values, 2, 0) == 0.0f, failures);
        CHECK(values[0] == 0.0f, failures);

        // the ring holds the cells 4 to 8 units away, no farther than 6 along an axis
        for (const auto& offset : fusion::metrics::RingOffsets(kCell, kCell, 6.0)) {
            double distance = std::hypot(offset.row * kCell, offset.col * kCell);
            CHECK(distance >= 4.0 && distance <= 8.0 && std::abs(offset.row) <= 3, failures);
        }
    }

    {
        //10. missing cells: a missing corner removes slope but not general
        //    curvature; a missing side removes both; float and double agree
        std::vector<double> elevation = Surface([](double east, double north) { return 0.3 * east + 0.1 * north; });
        elevation[9 * kSize + 9] = -9999.0;   // the upper left neighbor of the middle cell
        ElevationGrid<double> grid = GridOf(elevation);
        std::vector<float> slope = ComputeTerrainProduct(grid, TerrainProduct::Slope, options);
        std::vector<float> curvature = ComputeTerrainProduct(grid, TerrainProduct::Curvature, options);
        CHECK(slope[10 * kSize + 10] == -9999.0f, failures);
        CHECK(IsClose(curvature[10 * kSize + 10], 0.0), failures);
        CHECK(slope[9 * kSize + 10] == -9999.0f && curvature[9 * kSize + 10] == -9999.0f, failures);

        std::vector<float> stored(elevation.begin(), elevation.end());
        ElevationGrid<float> storedGrid;
        storedGrid.elevation = &stored;
        storedGrid.cols = kSize;
        storedGrid.rows = kSize;
        storedGrid.cellWidth = kCell;
        storedGrid.cellHeight = kCell;
        std::vector<float> storedSlope = ComputeTerrainProduct(storedGrid, TerrainProduct::Slope, options);
        CHECK(IsClose(storedSlope[5 * kSize + 5], slope[5 * kSize + 5], 1e-3), failures);
    }

    std::cout << (failures == 0 ? "  OK\n" : "  FAILED\n");
    return failures;
}
