// Tests for the CRS layer (CoordRef, CoordTransform): reading a CRS, deciding
// whether two CRSs differ, moving coordinates and heights between them, and
// using one transform from several threads at once.
#include "fusion/crs/CoordRef.h"
#include "fusion/crs/CoordTransform.h"
#include "test_assert.h"

#include <cmath>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

// a projected CRS in meters and one in US survey feet, written out in full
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

fusion::crs::CoordRef MakeCrs(const std::string& text) {
    std::string error;
    fusion::crs::CoordRef crs = fusion::crs::CoordRef::FromText(text, error);
    if (!error.empty()) {
        std::cerr << "  could not read '" << text.substr(0, 40) << "': " << error << "\n";
    }
    return crs;
}

bool Near(double a, double b, double tolerance) {
    return std::fabs(a - b) <= tolerance;
}

} // namespace

int RunCrsTests() {
    std::cout << "CRS layer tests\n";
    int failures = 0;
    using fusion::crs::CoordRef;
    using fusion::crs::CoordTransform;

    // 1. reading a CRS from an EPSG code
    {
        CoordRef utm10 = MakeCrs("EPSG:26910");
        CHECK(!utm10.IsEmpty(), failures);
        CHECK(utm10.IsProjected(), failures);
        CHECK(utm10.Codes() == "EPSG:26910", failures);
        CHECK(utm10.XYUnit().has_value() && utm10.XYUnit()->SameLengthAs({ "metre", 1.0 }), failures);
        CHECK(utm10.ZUnit().SameLengthAs({ "metre", 1.0 }), failures);
        CHECK(!utm10.HasVerticalCrs(), failures);
    }

    // 2. a geographic CRS has no linear horizontal unit; its heights are unknown
    {
        CoordRef geographic = MakeCrs("EPSG:4326");
        CHECK(!geographic.IsProjected(), failures);
        CHECK(!geographic.XYUnit().has_value(), failures);
        CHECK(!geographic.ZUnit().IsKnown(), failures);
    }

    // 3. a compound CRS carries a vertical part, and its unit gives the height unit
    {
        CoordRef compound = MakeCrs("EPSG:26910+5703");
        CHECK(!compound.IsEmpty(), failures);
        CHECK(compound.HasVerticalCrs(), failures);
        CHECK(compound.ZUnit().SameLengthAs({ "metre", 1.0 }), failures);
        CHECK(compound.Codes() == "EPSG:26910+5703", failures);
    }

    // 4. a US survey foot CRS reports that unit for heights as well
    {
        CoordRef washingtonSouth = MakeCrs("EPSG:2927");
        CHECK(washingtonSouth.ZUnit().SameLengthAs({ "US survey foot", 0.304800609601219 }), failures);
        CHECK(!washingtonSouth.ZUnit().SameLengthAs({ "foot", 0.3048 }), failures);
    }

    // 5. text that is not a CRS is refused with a message
    {
        std::string error;
        CoordRef bad = CoordRef::FromText("not a crs", error);
        CHECK(bad.IsEmpty(), failures);
        CHECK(!error.empty(), failures);
        CoordRef blank = CoordRef::FromText("   ", error);
        CHECK(blank.IsEmpty() && !error.empty(), failures);
    }

    // 6. consistency: same, different, empty, and rounded parameters
    {
        CoordRef utm10 = MakeCrs("EPSG:26910");
        CoordRef utm11 = MakeCrs("EPSG:26911");
        CoordRef empty;
        CHECK(utm10.IsConsistentHoriz(utm10), failures);
        CHECK(!utm10.IsConsistentHoriz(utm11), failures);
        CHECK(utm10.IsConsistentHoriz(empty) && empty.IsConsistentHoriz(utm10), failures);

        CoordRef meters = MakeCrs(kWktMeters);
        CoordRef feet = MakeCrs(kWktUsFeet);
        CHECK(!meters.IsConsistentHoriz(feet), failures);
        CHECK(!meters.IsConsistentZUnits(feet), failures);
        CHECK(meters.IsConsistentZUnits(empty), failures);

        // the same CRS with its ellipsoid flattening written with a rounding
        // difference, as some LAS writers do, must not count as different
        std::string wkt = utm10.WKT();
        std::string original = "298.257222101";
        size_t at = wkt.find(original);
        CHECK(at != std::string::npos, failures);
        if (at != std::string::npos) {
            wkt.replace(at, original.size(), "298.257222096");
            CoordRef rounded = MakeCrs(wkt);
            CHECK(!rounded.IsEmpty(), failures);
            CHECK(rounded.IsConsistentHoriz(utm10), failures);
            CHECK(utm10.IsConsistentHoriz(rounded), failures);
        }
    }

    // 7. no transformation needed for the same CRS
    {
        CoordRef utm10 = MakeCrs("EPSG:26910");
        const CoordTransform& same = CoordTransform::Get(utm10, utm10);
        CHECK(same.IsValid(), failures);
        CHECK(same.IsIdentity(), failures);
        double x = 123456.7, y = 7654321.0, z = 12.5;
        size_t failed = same.Transform(&x, &y, &z, 1, sizeof(double));
        CHECK(failed == 0 && x == 123456.7 && y == 7654321.0 && z == 12.5, failures);
    }

    // 8. meters to feet: same projection, the point at the false origin
    {
        CoordRef meters = MakeCrs(kWktMeters);
        CoordRef feet = MakeCrs(kWktUsFeet);
        const CoordTransform& toFeet = CoordTransform::Get(meters, feet);
        CHECK(toFeet.IsValid(), failures);
        CHECK(toFeet.NeedsHorizontal() && toFeet.NeedsZConversion(), failures);
        double x = 500000.0, y = 0.0, z = 100.0;
        toFeet.Transform(&x, &y, &z, 1, sizeof(double));
        CHECK(Near(x, 1640416.667, 0.01), failures);
        CHECK(Near(y, 0.0, 0.01), failures);
        CHECK(Near(z, 100.0 / 0.304800609601219, 1e-6), failures);

        // and back again
        const CoordTransform& toMeters = CoordTransform::Get(feet, meters);
        toMeters.Transform(&x, &y, &z, 1, sizeof(double));
        CHECK(Near(x, 500000.0, 0.01) && Near(y, 0.0, 0.01) && Near(z, 100.0, 1e-6), failures);
    }

    // 9. UTM to longitude and latitude: the point on the central meridian at the equator
    {
        CoordRef utm10 = MakeCrs("EPSG:26910");
        CoordRef geographic = MakeCrs("EPSG:4269");
        const CoordTransform& toGeographic = CoordTransform::Get(utm10, geographic);
        CHECK(toGeographic.IsValid(), failures);
        double x = 500000.0, y = 0.0;
        toGeographic.Transform(&x, nullptr, nullptr, 0, sizeof(double)); // count 0: nothing happens
        CHECK(x == 500000.0, failures);
        toGeographic.Transform(&x, &y, nullptr, 1, sizeof(double));
        CHECK(Near(x, -123.0, 1e-8), failures);  // longitude first
        CHECK(Near(y, 0.0, 1e-8), failures);
    }

    // 10. points stored in a struct: the stride moves from point to point
    {
        struct Point {
            double x;
            double y;
            double z;
            int other;
        };
        CoordRef meters = MakeCrs(kWktMeters);
        CoordRef feet = MakeCrs(kWktUsFeet);
        const CoordTransform& toFeet = CoordTransform::Get(meters, feet);
        std::vector<Point> points = { { 500000.0, 0.0, 10.0, 7 }, { 500100.0, 200.0, 20.0, 8 } };
        toFeet.Transform(&points[0].x, &points[0].y, &points[0].z, points.size(), sizeof(Point));
        CHECK(Near(points[1].x, 1640416.667 + 100.0 / 0.304800609601219, 0.01), failures);
        CHECK(Near(points[1].y, 200.0 / 0.304800609601219, 0.01), failures);
        CHECK(Near(points[1].z, 20.0 / 0.304800609601219, 1e-6), failures);
        CHECK(points[0].other == 7 && points[1].other == 8, failures);
    }

    // 11. a box in UTM becomes a box in longitude and latitude that holds it
    {
        CoordRef utm10 = MakeCrs("EPSG:26910");
        CoordRef geographic = MakeCrs("EPSG:4269");
        const CoordTransform& toGeographic = CoordTransform::Get(utm10, geographic);
        double minX = 0, minY = 0, maxX = 0, maxY = 0;
        bool ok = toGeographic.TransformExtent(400000, 5000000, 600000, 5100000, minX, minY, maxX, maxY);
        CHECK(ok, failures);
        CHECK(minX > -124.7 && minX < -124.0, failures);
        CHECK(maxX > -122.0 && maxX < -121.2, failures);
        CHECK(minY > 45.0 && minY < 45.2, failures);
        CHECK(maxY > 45.9 && maxY < 46.2, failures);

        // every transformed corner and mid-edge point lies inside the box
        double edgeX[3] = { 400000, 500000, 600000 };
        double edgeY[3] = { 5000000, 5050000, 5100000 };
        for (int x_i = 0; x_i < 3; ++x_i) {
            for (int y_i = 0; y_i < 3; ++y_i) {
                double px = edgeX[x_i];
                double py = edgeY[y_i];
                toGeographic.Transform(&px, &py, nullptr, 1, sizeof(double));
                CHECK(px >= minX - 1e-9 && px <= maxX + 1e-9 && py >= minY - 1e-9 && py <= maxY + 1e-9, failures);
            }
        }
    }

    // 12. an empty source or destination never changes coordinates
    {
        CoordRef empty;
        CoordRef utm10 = MakeCrs("EPSG:26910");
        const CoordTransform& fromEmpty = CoordTransform::Get(empty, utm10);
        CHECK(fromEmpty.IsValid() && fromEmpty.IsIdentity(), failures);
        const CoordTransform& toEmpty = CoordTransform::Get(utm10, empty);
        CHECK(toEmpty.IsValid() && toEmpty.IsIdentity(), failures);
    }

    // 13. the same pair of CRSs always gives the same transform object
    {
        CoordRef meters = MakeCrs(kWktMeters);
        CoordRef feet = MakeCrs(kWktUsFeet);
        const CoordTransform& first = CoordTransform::Get(meters, feet);
        const CoordTransform& second = CoordTransform::Get(MakeCrs(kWktMeters), MakeCrs(kWktUsFeet));
        CHECK(&first == &second, failures);
        CHECK(!first.Describe().empty(), failures);
    }

    // 14. one transform used from several threads gives the single-thread answer
    {
        CoordRef utm10 = MakeCrs("EPSG:26910");
        CoordRef utm11 = MakeCrs("EPSG:26911");
        const CoordTransform& transform = CoordTransform::Get(utm10, utm11);
        CHECK(transform.IsValid() && transform.NeedsHorizontal(), failures);

        const size_t pointCount = 20000;
        std::vector<double> sourceX(pointCount);
        std::vector<double> sourceY(pointCount);
        for (size_t point_i = 0; point_i < pointCount; ++point_i) {
            sourceX[point_i] = 600000.0 + 0.37 * point_i;
            sourceY[point_i] = 5000000.0 + 0.11 * point_i;
        }
        std::vector<double> expectedX = sourceX;
        std::vector<double> expectedY = sourceY;
        transform.Transform(expectedX.data(), expectedY.data(), nullptr, pointCount, sizeof(double));

        const int threadCount = 8;
        std::vector<std::vector<double>> resultX(threadCount, sourceX);
        std::vector<std::vector<double>> resultY(threadCount, sourceY);
        std::vector<std::thread> threads;
        for (int thread_i = 0; thread_i < threadCount; ++thread_i) {
            threads.emplace_back([&, thread_i]() {
                transform.Transform(resultX[thread_i].data(), resultY[thread_i].data(), nullptr, pointCount, sizeof(double));
            });
        }
        for (std::thread& thread : threads) {
            thread.join();
        }
        bool isEveryThreadEqual = true;
        for (int thread_i = 0; thread_i < threadCount; ++thread_i) {
            if (resultX[thread_i] != expectedX || resultY[thread_i] != expectedY) {
                isEveryThreadEqual = false;
            }
        }
        CHECK(isEveryThreadEqual, failures);
        CHECK(expectedX[0] != sourceX[0], failures);
    }

    // 15. changing the height unit of a CRS changes what a transform does to heights
    {
        CoordRef utm10 = MakeCrs("EPSG:26910");
        CoordRef utm10Feet = utm10;
        utm10Feet.SetZUnit({ "foot", 0.3048 });
        CHECK(utm10Feet.IsConsistentHoriz(utm10), failures);
        CHECK(!utm10Feet.IsConsistentZUnits(utm10), failures);
        const CoordTransform& heights = CoordTransform::Get(utm10Feet, utm10);
        CHECK(heights.IsValid() && !heights.NeedsHorizontal() && heights.NeedsZConversion(), failures);
        double x = 1.0, y = 2.0, z = 10.0;
        heights.Transform(&x, &y, &z, 1, sizeof(double));
        CHECK(x == 1.0 && y == 2.0 && Near(z, 3.048, 1e-9), failures);
    }

    if (failures == 0) {
        std::cout << "  all CRS layer tests passed\n";
    }
    return failures;
}
