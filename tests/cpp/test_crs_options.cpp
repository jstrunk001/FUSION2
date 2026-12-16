// Tests for the coordinate system decisions every tool shares (CrsOptions):
// which CRS a set of inputs is read in, what happens when an input declares no
// CRS, when a ground raster needs converting, and that the ground sampler and
// the raster reader return converted values.
#include "fusion/cli/CrsOptions.h"
#include "fusion/crs/CoordRef.h"
#include "fusion/crs/CoordTransform.h"
#include "fusion/raster/GDALRaster.h"
#include "fusion/raster/RasterPointReader.h"
#include "test_assert.h"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

fusion::crs::CoordRef MakeCrsForOptions(const std::string& text) {
    std::string error;
    fusion::crs::CoordRef crs = fusion::crs::CoordRef::FromText(text, error);
    if (!error.empty()) {
        std::cerr << "  could not read '" << text << "': " << error << "\n";
    }
    return crs;
}

bool IsNear(double a, double b, double tolerance) {
    return std::fabs(a - b) <= tolerance;
}

bool Contains(const std::string& text, const std::string& piece) {
    return text.find(piece) != std::string::npos;
}

} // namespace

int RunCrsOptionsTests() {
    std::cout << "CRS options tests (input survey, missing CRS, ground conversion)\n";
    int failures = 0;
    using fusion::cli::CrsOptions;
    using fusion::crs::CoordRef;
    using fusion::crs::CoordTransform;

    // the systems used below: UTM 10N in meters, Washington South in US survey feet,
    // and the same UTM 10N horizontal system with a vertical part in feet
    CoordRef utm10 = MakeCrsForOptions("EPSG:26910");
    CoordRef washingtonSouthFeet = MakeCrsForOptions("EPSG:2927");
    CoordRef utm10HeightsMeters = MakeCrsForOptions("EPSG:26910+5703");
    CoordRef utm10HeightsFeet = MakeCrsForOptions("EPSG:26910+6360");
    CHECK(!utm10.IsEmpty() && !washingtonSouthFeet.IsEmpty(), failures);
    CHECK(!utm10HeightsMeters.IsEmpty() && !utm10HeightsFeet.IsEmpty(), failures);
    CoordRef nothing;

    // 1. every input declares the same system: it is the target and nothing is converted
    {
        CrsOptions options;
        CrsOptions::InputCrsSurvey survey = options.SurveyInputCrs({ utm10, utm10, utm10 });
        CHECK(survey.targetCrs.Codes() == "EPSG:26910", failures);
        CHECK(!survey.isConversionNeeded, failures);
        CHECK(survey.numConverted == 0 && survey.numWithoutCrs == 0, failures);
        CHECK(survey.summary.empty() && survey.error.empty(), failures);
    }

    // 2. mixed systems: the most common one is the target, the others are counted, and the summary names both
    {
        CrsOptions options;
        CrsOptions::InputCrsSurvey survey = options.SurveyInputCrs({ utm10, washingtonSouthFeet, utm10 });
        CHECK(survey.targetCrs.Codes() == "EPSG:26910", failures);
        CHECK(survey.isConversionNeeded, failures);
        CHECK(survey.numConverted == 1, failures);
        CHECK(survey.error.empty(), failures);
        CHECK(Contains(survey.summary, "EPSG:26910") && Contains(survey.summary, "EPSG:2927"), failures);
        CHECK(Contains(survey.summary, "use /outcrs"), failures);
    }

    // 3. a tie goes to the system listed first
    {
        CrsOptions options;
        CrsOptions::InputCrsSurvey survey = options.SurveyInputCrs({ washingtonSouthFeet, utm10 });
        CHECK(survey.targetCrs.Codes() == "EPSG:2927", failures);
        CHECK(survey.numConverted == 1, failures);
    }

    // 4. /outcrs is the target even when it is not the most common system
    {
        CrsOptions options;
        options.outCrs = washingtonSouthFeet;
        CrsOptions::InputCrsSurvey survey = options.SurveyInputCrs({ utm10, utm10, utm10 });
        CHECK(survey.targetCrs.Codes() == "EPSG:2927", failures);
        CHECK(survey.isConversionNeeded && survey.numConverted == 3, failures);
        CHECK(Contains(survey.summary, "from /outcrs"), failures);
    }

    // 5. /outcrs equal to what every input declares converts nothing
    {
        CrsOptions options;
        options.outCrs = utm10;
        CrsOptions::InputCrsSurvey survey = options.SurveyInputCrs({ utm10, utm10 });
        CHECK(!survey.isConversionNeeded && survey.numConverted == 0, failures);
    }

    // 6. missing CRS: one input declares none, the others agree. Nothing is converted,
    //    the input is read as already in the shared system, and the summary says so
    {
        CrsOptions options;
        CrsOptions::InputCrsSurvey survey = options.SurveyInputCrs({ utm10, nothing, utm10 });
        CHECK(survey.targetCrs.Codes() == "EPSG:26910", failures);
        CHECK(!survey.isConversionNeeded, failures);
        CHECK(survey.numWithoutCrs == 1, failures);
        CHECK(Contains(survey.summary, "declare no coordinate system"), failures);
        CHECK(Contains(survey.summary, "/incrs"), failures);
    }

    // 7. missing CRS with mixed systems: the summary reports both facts
    {
        CrsOptions options;
        CrsOptions::InputCrsSurvey survey = options.SurveyInputCrs({ utm10, washingtonSouthFeet, utm10, nothing });
        CHECK(survey.isConversionNeeded && survey.numConverted == 1 && survey.numWithoutCrs == 1, failures);
        CHECK(Contains(survey.summary, "declare no coordinate system"), failures);
    }

    // 8. missing CRS everywhere and no /outcrs: there is no target, nothing is converted, and nothing is said
    {
        CrsOptions options;
        CrsOptions::InputCrsSurvey survey = options.SurveyInputCrs({ nothing, nothing });
        CHECK(survey.targetCrs.IsEmpty(), failures);
        CHECK(!survey.isConversionNeeded, failures);
        CHECK(survey.summary.empty(), failures);
    }

    // 9. missing CRS everywhere with /outcrs: the inputs are read as already in /outcrs, and the summary says so
    {
        CrsOptions options;
        options.outCrs = utm10;
        CrsOptions::InputCrsSurvey survey = options.SurveyInputCrs({ nothing, nothing });
        CHECK(survey.targetCrs.Codes() == "EPSG:26910", failures);
        CHECK(!survey.isConversionNeeded && survey.numWithoutCrs == 2, failures);
        CHECK(Contains(survey.summary, "declare no coordinate system"), failures);
    }

    // 10. /incrs replaces what the inputs declare, so mixed declarations no longer convert
    {
        CrsOptions options;
        options.inCrs = utm10;
        CrsOptions::InputCrsSurvey survey = options.SurveyInputCrs({ utm10, washingtonSouthFeet, nothing });
        CHECK(survey.targetCrs.Codes() == "EPSG:26910", failures);
        CHECK(!survey.isConversionNeeded && survey.numWithoutCrs == 0, failures);
        CHECK(survey.summary.empty(), failures);
    }

    // 11. /incrs supplies a CRS for inputs that declare none, and /outcrs then converts from it
    {
        CrsOptions options;
        options.inCrs = utm10;
        options.outCrs = washingtonSouthFeet;
        CrsOptions::InputCrsSurvey survey = options.SurveyInputCrs({ nothing, nothing });
        CHECK(survey.targetCrs.Codes() == "EPSG:2927", failures);
        CHECK(survey.isConversionNeeded && survey.numConverted == 2, failures);
        CHECK(survey.numWithoutCrs == 0, failures);
    }

    // 12. same horizontal system with different height units: converted, unless /noautoz
    {
        CrsOptions options;
        CrsOptions::InputCrsSurvey withUnits = options.SurveyInputCrs({ utm10HeightsMeters, utm10HeightsFeet, utm10HeightsMeters });
        CHECK(withUnits.isConversionNeeded && withUnits.numConverted == 1, failures);

        options.convertHeights = false;
        CrsOptions::InputCrsSurvey withoutUnits = options.SurveyInputCrs({ utm10HeightsMeters, utm10HeightsFeet, utm10HeightsMeters });
        CHECK(!withoutUnits.isConversionNeeded && withoutUnits.numConverted == 0, failures);
    }

    // 13. ground raster in the same CRS: no conversion, no warning
    {
        CrsOptions options;
        CrsOptions::GroundConversion conversion = options.PrepareGroundConversion(utm10, utm10.WKT());
        CHECK(!conversion.IsActive(), failures);
        CHECK(conversion.warning.empty() && conversion.error.empty(), failures);
        CHECK(IsNear(conversion.valueFactor, 1.0, 1e-12), failures);
    }

    // 14. ground raster in feet, points in meters: converted, heights come back in meters (feet times 0.3048)
    {
        CrsOptions options;
        CrsOptions::GroundConversion conversion = options.PrepareGroundConversion(utm10, washingtonSouthFeet.WKT());
        CHECK(conversion.IsActive(), failures);
        CHECK(conversion.error.empty(), failures);
        CHECK(IsNear(conversion.valueFactor, 0.3048006096, 1e-6), failures);
        CHECK(Contains(conversion.warning, "EPSG:2927") && Contains(conversion.warning, "EPSG:26910"), failures);

        // with /noautoz the horizontal conversion stays and heights are left alone
        options.convertHeights = false;
        CrsOptions::GroundConversion noUnits = options.PrepareGroundConversion(utm10, washingtonSouthFeet.WKT());
        CHECK(noUnits.IsActive() && IsNear(noUnits.valueFactor, 1.0, 1e-12), failures);
    }

    // 15. same horizontal system, different height units: converted only for the heights
    {
        CrsOptions options;
        CrsOptions::GroundConversion conversion = options.PrepareGroundConversion(utm10HeightsMeters, utm10HeightsFeet.WKT());
        CHECK(conversion.IsActive(), failures);
        CHECK(IsNear(conversion.valueFactor, 0.3048006096, 1e-6), failures);

        options.convertHeights = false;
        CHECK(!options.PrepareGroundConversion(utm10HeightsMeters, utm10HeightsFeet.WKT()).IsActive(), failures);
    }

    // 16. /dtmcrs replaces what the raster declares, including when it declares nothing
    {
        CrsOptions options;
        options.dtmCrs = washingtonSouthFeet;
        CrsOptions::GroundConversion conversion = options.PrepareGroundConversion(utm10, "");
        CHECK(conversion.IsActive() && conversion.groundCrs.Codes() == "EPSG:2927", failures);
    }

    // 17. missing CRS on the ground raster: not converted, and the warning says what to give
    {
        CrsOptions options;
        CrsOptions::GroundConversion conversion = options.PrepareGroundConversion(utm10, "");
        CHECK(!conversion.IsActive(), failures);
        CHECK(Contains(conversion.warning, "ground raster declares no coordinate system"), failures);
        CHECK(Contains(conversion.warning, "/dtmcrs"), failures);
    }

    // 18. missing CRS on the points: not converted, and the warning says what to give
    {
        CrsOptions options;
        CrsOptions::GroundConversion conversion = options.PrepareGroundConversion(nothing, washingtonSouthFeet.WKT());
        CHECK(!conversion.IsActive(), failures);
        CHECK(Contains(conversion.warning, "inputs declare no coordinate system"), failures);
        CHECK(Contains(conversion.warning, "/incrs"), failures);
    }

    // 19. neither side declares a CRS: nothing to compare and nothing to say
    {
        CrsOptions options;
        CrsOptions::GroundConversion conversion = options.PrepareGroundConversion(nothing, "");
        CHECK(!conversion.IsActive() && conversion.warning.empty() && conversion.error.empty(), failures);
    }

    // 20. the ground sampler and the raster reader return converted values from a real raster
    {
        std::filesystem::path dir = std::filesystem::temp_directory_path() / "fusion_crs_options_test";
        std::filesystem::create_directories(dir);
        std::filesystem::path rasterPath = dir / "ground_utm10_meters.tif";

        // a 20 x 20 cell raster in UTM 10N, 100 m cells, whose value is a plane in meters:
        // value = 100 + 0.01 * (x - x0) + 0.02 * (y - y0)
        const int cols = 20;
        const int rows = 20;
        const double cell = 100.0;
        const double x0 = 649000.0;
        const double yTop = 5151000.0;
        const double y0 = yTop - rows * cell;
        auto plane = [&](double x, double y) { return 100.0 + 0.01 * (x - x0) + 0.02 * (y - y0); };
        std::vector<float> values(static_cast<size_t>(cols) * rows);
        for (int row_i = 0; row_i < rows; ++row_i) {
            for (int col_i = 0; col_i < cols; ++col_i) {
                double centerX = x0 + (col_i + 0.5) * cell;
                double centerY = yTop - (row_i + 0.5) * cell;
                values[static_cast<size_t>(row_i) * cols + col_i] = static_cast<float>(plane(centerX, centerY));
            }
        }
        double geotransform[6] = { x0, cell, 0.0, yTop, 0.0, -cell };
        {
            fusion::raster::GDALRaster out;
            CHECK(out.Create(rasterPath, cols, rows, 1, "Float32", "GTiff", utm10.WKT(), geotransform, -9999.0), failures);
            CHECK(out.WriteBandData(1, values), failures);
            out.Close();
        }
        fusion::raster::GDALRaster ground;
        CHECK(ground.Open(rasterPath), failures);

        // a point inside the raster, given in Washington South feet
        const double pointUtmX = 649850.0;
        const double pointUtmY = 5150250.0;
        const CoordTransform& utmToFeet = CoordTransform::Get(utm10, washingtonSouthFeet);
        CHECK(utmToFeet.IsValid(), failures);
        double pointFeetX = pointUtmX;
        double pointFeetY = pointUtmY;
        CHECK(utmToFeet.Transform(&pointFeetX, &pointFeetY, nullptr, 1, sizeof(double)) == 0, failures);

        // the points are in feet; the raster is in meters, so its values come back in feet
        CrsOptions options;
        CrsOptions::GroundConversion conversion = options.PrepareGroundConversion(washingtonSouthFeet, utm10.WKT());
        CHECK(conversion.IsActive(), failures);
        fusion::raster::BilinearSampler sampler(ground);
        sampler.SetPointConversion(conversion.pointsToGround, conversion.valueFactor);
        std::optional<double> sampled = sampler.Sample(pointFeetX, pointFeetY);
        double expectedFeet = plane(pointUtmX, pointUtmY) / 0.3048006096;
        CHECK(sampled.has_value(), failures);
        CHECK(sampled.has_value() && IsNear(*sampled, expectedFeet, 0.05), failures);

        // a point far outside the raster has no value
        CHECK(!sampler.Sample(pointFeetX + 1.0e6, pointFeetY).has_value(), failures);

        // without the conversion, the same feet coordinates miss the raster entirely
        fusion::raster::BilinearSampler plainSampler(ground);
        CHECK(!plainSampler.Sample(pointFeetX, pointFeetY).has_value(), failures);

        // the raster reader returns each pixel converted to feet, with its value in feet
        fusion::raster::RasterPointReader reader;
        CHECK(reader.Open(rasterPath), failures);
        const CoordTransform& utmToFeetForPixels = CoordTransform::Get(utm10, washingtonSouthFeet);
        reader.SetConversion(&utmToFeetForPixels);
        fusion::lidar::PointRecord firstPixel;
        CHECK(reader.ReadNextPoint(firstPixel), failures);
        double firstCenterX = x0 + 0.5 * cell;
        double firstCenterY = yTop - 0.5 * cell;
        double expectedPixelX = firstCenterX;
        double expectedPixelY = firstCenterY;
        utmToFeet.Transform(&expectedPixelX, &expectedPixelY, nullptr, 1, sizeof(double));
        CHECK(IsNear(firstPixel.x, expectedPixelX, 1e-6) && IsNear(firstPixel.y, expectedPixelY, 1e-6), failures);
        CHECK(IsNear(firstPixel.z, plane(firstCenterX, firstCenterY) / 0.3048006096, 0.01), failures);
        size_t pixelCount = 1;
        fusion::lidar::PointRecord pixel;
        while (reader.ReadNextPoint(pixel)) {
            pixelCount++;
        }
        CHECK(pixelCount == static_cast<size_t>(cols) * rows, failures);
        reader.Close();
        ground.Close();
    }

    if (failures == 0) {
        std::cout << "  all CRS options tests passed\n";
    }
    return failures;
}
