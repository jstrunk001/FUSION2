// Tests for the height rounding used by gridmetrics' elev_* metrics, and for
// BilinearSampler, the fast ground lookup that must return exactly what
// GDALRaster::GetElevation() returns.
#include "fusion/metrics/HeightRounding.h"
#include "fusion/metrics/PointCloudStats.h"
#include "fusion/raster/GDALRaster.h"
#include "test_assert.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {

// a projected CRS in meters and one in US survey feet, written out in full
// so no PROJ database lookup is needed
const char* kWktMeters =
    "PROJCS[\"test meters\",GEOGCS[\"WGS 84\",DATUM[\"WGS_1984\",SPHEROID[\"WGS 84\",6378137,298.257223563]],"
    "PRIMEM[\"Greenwich\",0],UNIT[\"degree\",0.0174532925199433]],PROJECTION[\"Transverse_Mercator\"],"
    "PARAMETER[\"latitude_of_origin\",0],PARAMETER[\"central_meridian\",-123],PARAMETER[\"scale_factor\",0.9996],"
    "PARAMETER[\"false_easting\",500000],PARAMETER[\"false_northing\",0],UNIT[\"metre\",1]]";
const char* kWktUsFeet =
    "PROJCS[\"test feet\",GEOGCS[\"WGS 84\",DATUM[\"WGS_1984\",SPHEROID[\"WGS 84\",6378137,298.257223563]],"
    "PRIMEM[\"Greenwich\",0],UNIT[\"degree\",0.0174532925199433]],PROJECTION[\"Transverse_Mercator\"],"
    "PARAMETER[\"latitude_of_origin\",0],PARAMETER[\"central_meridian\",-123],PARAMETER[\"scale_factor\",0.9996],"
    "PARAMETER[\"false_easting\",1640416.667],PARAMETER[\"false_northing\",0],UNIT[\"US survey foot\",0.304800609601219]]";

} // namespace

int RunHeightRoundingTests() {
    std::cout << "Height rounding and BilinearSampler tests\n";
    int failures = 0;

    // 1. choosing the rounding: units from the CRS, /zunits overrides, /zexact turns it off
    {
        fusion::metrics::HeightRounding rounding;
        std::string errorMessage;

        CHECK(fusion::metrics::ResolveHeightRounding(false, "", kWktMeters, rounding, errorMessage), failures);
        CHECK(rounding.isEnabled && rounding.units == "m" && rounding.multiplier == 50, failures);

        CHECK(fusion::metrics::ResolveHeightRounding(false, "", kWktUsFeet, rounding, errorMessage), failures);
        CHECK(rounding.isEnabled && rounding.units == "ft" && rounding.multiplier == 15, failures);

        CHECK(fusion::metrics::ResolveHeightRounding(false, "ft", kWktMeters, rounding, errorMessage), failures);
        CHECK(rounding.isEnabled && rounding.units == "ft" && rounding.unitsSource == "/zunits", failures);

        CHECK(fusion::metrics::ResolveHeightRounding(true, "", kWktMeters, rounding, errorMessage), failures);
        CHECK(!rounding.isEnabled, failures);

        CHECK(fusion::metrics::ResolveHeightRounding(false, "", "", rounding, errorMessage), failures);
        CHECK(!rounding.isEnabled, failures);

        CHECK(!fusion::metrics::ResolveHeightRounding(false, "cm", kWktMeters, rounding, errorMessage), failures);
    }

    // 2. Round(): whole steps, at most half a step away, and exact for whole feet
    {
        fusion::metrics::HeightRounding rounding;
        rounding.isEnabled = true;
        rounding.multiplier = 15;
        CHECK(rounding.Round(1.0) == 1.0f, failures);
        CHECK(rounding.Round(2.0) == 2.0f, failures);
        std::mt19937 rng(3);
        std::uniform_real_distribution<double> heightDist(-50.0, 300.0);
        double worstChange = 0.0;
        for (int i = 0; i < 100000; ++i) {
            double height = heightDist(rng);
            worstChange = std::max(worstChange, std::abs(rounding.Round(height) - height));
        }
        CHECK(worstChange <= 0.5 / 15.0 + 1e-5, failures);
    }

    // 3. SortRoundedHeights() equals std::sort, for counted and for wide (fallback) cells
    {
        std::mt19937 rng(9);
        for (int multiplier : {50, 15}) {
            fusion::metrics::HeightRounding rounding;
            rounding.isEnabled = true;
            rounding.multiplier = multiplier;
            for (double spread : {30.0, 5000.0}) {
                std::uniform_real_distribution<double> heightDist(-2.0, spread);
                std::vector<float> heights;
                for (int i = 0; i < 2500; ++i) {
                    heights.push_back(rounding.Round(heightDist(rng)));
                }
                std::vector<float> expected = heights;
                std::sort(expected.begin(), expected.end());
                fusion::metrics::SortRoundedHeights(heights, multiplier);
                CHECK(heights == expected, failures);
            }
        }
    }

    // 4. BilinearSampler returns exactly what GetElevation() returns, NoData and edges included
    {
        // A. a 60 x 40 ground raster with a few NoData cells, 15-unit cells
        const int cols = 60;
        const int rows = 40;
        const double noDataValue = -9999.0;
        std::filesystem::path groundPath = std::filesystem::temp_directory_path() / "fusion_test_bilinear_sampler.tif";
        double geotransform[6] = {1000.0, 15.0, 0.0, 5000.0, 0.0, -15.0};
        std::mt19937 rng(21);
        std::uniform_real_distribution<float> elevationDist(100.0f, 900.0f);
        std::vector<float> groundValues(static_cast<size_t>(cols) * rows);
        for (size_t i = 0; i < groundValues.size(); ++i) {
            groundValues[i] = (i % 37 == 0) ? static_cast<float>(noDataValue) : elevationDist(rng);
        }
        {
            fusion::raster::GDALRaster groundWriter;
            CHECK(groundWriter.Create(groundPath, cols, rows, 1, "Float32", "GTiff", kWktUsFeet, geotransform, noDataValue), failures);
            CHECK(groundWriter.WriteBandData(1, groundValues), failures);
            groundWriter.Close();
        }

        // B. compare at random points over and just beyond the raster
        fusion::raster::GDALRaster groundRaster;
        CHECK(groundRaster.Open(groundPath), failures);
        fusion::raster::BilinearSampler sampler(groundRaster);
        std::uniform_real_distribution<double> xDist(1000.0 - 40.0, 1000.0 + cols * 15.0 + 40.0);
        std::uniform_real_distribution<double> yDist(5000.0 - rows * 15.0 - 40.0, 5000.0 + 40.0);
        int numMismatches = 0;
        for (int i = 0; i < 20000; ++i) {
            double x = xDist(rng);
            double y = yDist(rng);
            auto expected = groundRaster.GetElevation(x, y, fusion::raster::SampleMethod::Bilinear);
            auto sampled = sampler.Sample(x, y);
            bool isSame = (expected.has_value() == sampled.has_value()) && (!expected || *expected == *sampled);
            if (!isSame) {
                numMismatches++;
            }
        }
        CHECK(numMismatches == 0, failures);
        groundRaster.Close();
        std::filesystem::remove(groundPath);
    }

    std::cout << (failures == 0 ? "  all passed\n" : ("  " + std::to_string(failures) + " failure(s)\n"));
    return failures;
}
