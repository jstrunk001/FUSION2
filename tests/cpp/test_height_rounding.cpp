// Tests for the height rounding used by gridmetrics' ht_* metrics, and for
// BilinearSampler, the fast ground lookup that must return exactly what
// GDALRaster::GetElevation() returns.
#include "fusion/crs/LasCrs.h"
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
        CHECK(rounding.isEnabled && rounding.units == "ft" && rounding.multiplier == 16, failures);

        CHECK(fusion::metrics::ResolveHeightRounding(false, "ft", kWktMeters, rounding, errorMessage), failures);
        CHECK(rounding.isEnabled && rounding.units == "ft" && rounding.unitsSource == "/zunits", failures);

        CHECK(fusion::metrics::ResolveHeightRounding(true, "", kWktMeters, rounding, errorMessage), failures);
        CHECK(!rounding.isEnabled, failures);

        CHECK(fusion::metrics::ResolveHeightRounding(false, "", "", rounding, errorMessage), failures);
        CHECK(!rounding.isEnabled, failures);

        CHECK(!fusion::metrics::ResolveHeightRounding(false, "cm", kWktMeters, rounding, errorMessage), failures);
    }

    // 1b. GeoKey VLR 34735 headers resolve through CrsFromLasHeader to the same
    //     HeightRounding units as WKT headers (meters and US survey feet)
    {
        auto makeGeoKeyHeader = [](uint16_t projectedEpsg) {
            fusion::lidar::LASHeaderInfo h;
            fusion::lidar::LASHeaderInfo::RawVLR vlr;
            vlr.recordID = 34735;
            // KeyDirectory header (4 uint16) + GTModelTypeGeoKey(1024)=1 + ProjectedCSTypeGeoKey(3072)=epsg
            const uint16_t words[] = {
                1, 1, 0, 2,
                1024, 0, 1, 1,
                3072, 0, 1, projectedEpsg
            };
            vlr.data.resize(sizeof(words));
            for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
                vlr.data[2 * i] = static_cast<uint8_t>(words[i] & 0xFF);
                vlr.data[2 * i + 1] = static_cast<uint8_t>((words[i] >> 8) & 0xFF);
            }
            h.geoKeyVLRs.push_back(std::move(vlr));
            return h;
        };

        std::string problem, errorMessage;
        fusion::metrics::HeightRounding rounding;
        auto metersHeader = makeGeoKeyHeader(26910);
        auto metersCrs = fusion::crs::CrsFromLasHeader(metersHeader, problem);
        CHECK(!metersCrs.IsEmpty(), failures);
        CHECK(fusion::metrics::ResolveHeightRounding(false, "", metersCrs.WKT(), rounding, errorMessage), failures);
        CHECK(rounding.isEnabled && rounding.units == "m" && rounding.multiplier == 50, failures);

        auto feetHeader = makeGeoKeyHeader(2286);
        auto feetCrs = fusion::crs::CrsFromLasHeader(feetHeader, problem);
        CHECK(!feetCrs.IsEmpty(), failures);
        CHECK(fusion::metrics::ResolveHeightRounding(false, "", feetCrs.WKT(), rounding, errorMessage), failures);
        CHECK(rounding.isEnabled && rounding.units == "ft" && rounding.multiplier == 16, failures);
        CHECK(fusion::crs::OutputWktFromLasHeader(feetHeader) == feetCrs.WKT(), failures);
    }

    // 2. Round(): the middle of the step, at most half a step away, and never
    //    in a different 0.5-unit mode bin than the height itself
    for (int multiplier : {50, 16}) {
        fusion::metrics::HeightRounding rounding;
        rounding.isEnabled = true;
        rounding.multiplier = multiplier;
        CHECK(rounding.Round(1.0) == static_cast<float>(1.0 + 0.5 / multiplier), failures);
        std::mt19937 rng(3);
        std::uniform_real_distribution<double> heightDist(-50.0, 300.0);
        double worstChange = 0.0;
        int numBinChanges = 0;
        for (int i = 0; i < 200000; ++i) {
            // A. random heights, plus heights at and just below a mode bin edge
            double height = heightDist(rng);
            if (i % 4 == 1) {
                height = std::floor(height * 2.0) / 2.0;
            } else if (i % 4 == 2) {
                height = std::nextafter(static_cast<float>(std::floor(height * 2.0) / 2.0), -1.0e9f);
            }
            float heightFloat = static_cast<float>(height);
            float rounded = rounding.Round(height);

            // B. distance from the stored float, and the mode bin of each
            worstChange = std::max(worstChange, std::abs(static_cast<double>(rounded) - heightFloat));
            if (std::floor(rounded / 0.5f) != std::floor(heightFloat / 0.5f)) {
                numBinChanges++;
            }
        }
        CHECK(worstChange <= 0.5 / multiplier + 1e-5, failures);
        CHECK(numBinChanges == 0, failures);
    }

    // 2b. the mode of a cell is the same with and without rounding
    {
        std::mt19937 rng(17);
        for (int multiplier : {50, 16}) {
            fusion::metrics::HeightRounding rounding;
            rounding.isEnabled = true;
            rounding.multiplier = multiplier;
            int numModeChanges = 0;
            for (int cell_i = 0; cell_i < 2000; ++cell_i) {
                // A. a few hundred heights, many close to bin edges, so near-tied bins are common
                std::uniform_int_distribution<int> binDist(4, 60);
                std::uniform_real_distribution<double> offsetDist(-0.03, 0.03);
                std::vector<float> heightsExact;
                std::vector<float> heightsRounded;
                for (int k = 0; k < 300; ++k) {
                    double height = binDist(rng) * 0.5 + offsetDist(rng);
                    heightsExact.push_back(static_cast<float>(height));
                    heightsRounded.push_back(rounding.Round(height));
                }

                // B. compare the modes
                float modeExact = fusion::metrics::ComputePointStatBundle(heightsExact).mode;
                fusion::metrics::SortRoundedHeights(heightsRounded, multiplier);
                float modeRounded = fusion::metrics::ComputePointStatBundleFromSorted(heightsRounded).mode;
                if (modeExact != modeRounded) {
                    numModeChanges++;
                }
            }
            CHECK(numModeChanges == 0, failures);
        }
    }

    // 3. SortRoundedHeights() equals std::sort, for counted and for wide (fallback) cells
    {
        std::mt19937 rng(9);
        for (int multiplier : {50, 16}) {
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

        // C. GridBilinearSampler at every pixel center of 1-unit target grids,
        //    some offset by a fraction of a pixel and some running past the edges
        int numGridMismatches = 0;
        int numGridSamples = 0;
        for (double originOffset : {0.0, 0.37, -25.0}) {
            fusion::raster::RasterInfo targetInfo;
            targetInfo.width = 120;
            targetInfo.height = 90;
            targetInfo.pixelWidth = 1.0;
            targetInfo.pixelHeight = 1.0;
            targetInfo.originX = 1000.0 + 100.0 + originOffset;
            targetInfo.originY = 5000.0 - 100.0 - originOffset;
            fusion::raster::GridBilinearSampler gridSampler(groundRaster, targetInfo);
            for (int targetRow = 0; targetRow < targetInfo.height; ++targetRow) {
                gridSampler.SetRow(targetRow);
                double y = fusion::raster::PixelCentreY(targetInfo, targetRow);
                for (int targetCol = 0; targetCol < targetInfo.width; ++targetCol) {
                    double x = fusion::raster::PixelCentreX(targetInfo, targetCol);
                    auto expected = groundRaster.GetElevation(x, y, fusion::raster::SampleMethod::Bilinear);
                    auto sampled = gridSampler.Sample(targetCol);
                    bool isSame = (expected.has_value() == sampled.has_value()) && (!expected || *expected == *sampled);
                    if (!isSame) {
                        numGridMismatches++;
                    }
                    numGridSamples++;
                }
            }
        }
        CHECK(numGridSamples == 3 * 120 * 90, failures);
        CHECK(numGridMismatches == 0, failures);

        groundRaster.Close();
        std::filesystem::remove(groundPath);
    }

    std::cout << (failures == 0 ? "  all passed\n" : ("  " + std::to_string(failures) + " failure(s)\n"));
    return failures;
}
