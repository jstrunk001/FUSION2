// Tests for GeoPackageWriter: each geometry type, typed fields, the CRS, the
// spatial index, and the rename that keeps an unfinished file from looking done.
#include "fusion/crs/CoordRef.h"
#include "fusion/raster/GDALRaster.h"
#include "fusion/vector/GeoPackageWriter.h"
#include "test_assert.h"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>

namespace {

using namespace fusion::vector;

std::filesystem::path ScratchPath(const std::string& name) {
    return std::filesystem::temp_directory_path() / ("fusion_tests_gpkg_" + name);
}

std::string UtmWkt() {
    std::string error;
    return fusion::crs::CoordRef::FromText("EPSG:26910", error).WKT();
}

int TestEveryGeometryType() {
    int failures = 0;
    const std::filesystem::path path = ScratchPath("types.gpkg");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);   // left by an earlier run of this test
    std::string error;
    {
        GeoPackageWriter writer;
        CHECK(writer.Open(path, error), failures);
        std::vector<FieldDef> fields = {{"id", FieldType::Integer}, {"big", FieldType::Integer64},
                                        {"height", FieldType::Real}, {"label", FieldType::Text}};
        int points = writer.AddLayer("tops", GeometryType::Point, fields, UtmWkt(), error);
        CHECK(points == 0, failures);
        int lines = writer.AddLayer("lines", GeometryType::MultiLineString, fields, UtmWkt(), error);
        int polygons = writer.AddLayer("polygons", GeometryType::Polygon, fields, UtmWkt(), error);
        int crowns = writer.AddLayer("crowns", GeometryType::MultiPolygon, fields, UtmWkt(), error);
        CHECK(crowns == 3, failures);

        std::vector<FieldValue> values = {int64_t(7), int64_t(5000000000), 31.25, std::string("a")};
        CHECK(writer.AddPoint(points, 500010.5, 5000020.25, values), failures);
        CHECK(writer.AddPoint(points, 500011.5, 5000021.25, {int64_t(8), std::monostate(), 1.0, std::string("b")}), failures);
        CHECK(writer.AddMultiLine(lines, {{{0, 0}, {3, 4}}, {{5, 5}}}, values), failures);
        CHECK(writer.AddMultiLine(lines, {}, values), failures);
        Polygon square;
        square.outer = {{0, 0}, {10, 0}, {10, 10}, {0, 10}};
        square.holes = {{{4, 4}, {6, 4}, {6, 6}, {4, 6}, {4, 4}}};
        CHECK(writer.AddPolygon(polygons, square, values), failures);
        CHECK(writer.AddPolygon(crowns, square, values), failures);
        Polygon second;
        second.outer = {{20, 20}, {30, 20}, {30, 30}};
        CHECK(writer.AddMultiPolygon(crowns, {square, second}, values), failures);
        CHECK(!std::filesystem::exists(path), failures);   // not there until Close()
        CHECK(writer.Close(error), failures);
        if (!error.empty()) std::cerr << "  " << error << "\n";
    }
    CHECK(std::filesystem::exists(path), failures);
    CHECK(!std::filesystem::exists(ScratchPath("types.partial.gpkg")), failures);

    // read it back with GDAL
    GDALDataset* dataset = static_cast<GDALDataset*>(GDALOpenEx(path.string().c_str(), GDAL_OF_VECTOR, nullptr, nullptr, nullptr));
    CHECK(dataset != nullptr, failures);
    if (dataset == nullptr) return failures;
    CHECK(dataset->GetLayerCount() == 4, failures);
    OGRLayer* tops = dataset->GetLayerByName("tops");
    CHECK(tops != nullptr && tops->GetFeatureCount() == 2, failures);
    if (tops != nullptr) {
        CHECK(tops->GetSpatialRef() != nullptr && std::string(tops->GetSpatialRef()->GetAuthorityCode(nullptr)) == "26910", failures);
        CHECK(tops->TestCapability(OLCFastSpatialFilter), failures);   // the spatial index exists
        OGRFeatureUniquePtr first(tops->GetNextFeature());
        CHECK(first->GetFieldAsInteger("id") == 7, failures);
        CHECK(first->GetFieldAsInteger64("big") == 5000000000LL, failures);
        CHECK(first->GetFieldAsDouble("height") == 31.25, failures);
        CHECK(std::string(first->GetFieldAsString("label")) == "a", failures);
        CHECK(first->GetGeometryRef()->toPoint()->getX() == 500010.5, failures);
        CHECK(first->GetGeometryRef()->toPoint()->getY() == 5000020.25, failures);
        OGRFeatureUniquePtr next(tops->GetNextFeature());
        CHECK(next->IsFieldNull(next->GetFieldIndex("big")), failures);
    }
    OGRLayer* lineLayer = dataset->GetLayerByName("lines");
    if (lineLayer != nullptr) {
        OGRFeatureUniquePtr line(lineLayer->GetNextFeature());
        CHECK(line->GetGeometryRef()->toMultiLineString()->getNumGeometries() == 1, failures);
        CHECK(std::abs(line->GetGeometryRef()->toMultiLineString()->get_Length() - 5.0) < 1e-12, failures);
        OGRFeatureUniquePtr empty(lineLayer->GetNextFeature());
        CHECK(empty != nullptr && empty->GetGeometryRef() == nullptr, failures);
    }
    OGRLayer* crownLayer = dataset->GetLayerByName("crowns");
    if (crownLayer != nullptr) {
        OGRFeatureUniquePtr one(crownLayer->GetNextFeature());
        CHECK(std::abs(one->GetGeometryRef()->toMultiPolygon()->get_Area() - 96.0) < 1e-9, failures);
        OGRFeatureUniquePtr two(crownLayer->GetNextFeature());
        CHECK(std::abs(two->GetGeometryRef()->toMultiPolygon()->get_Area() - 146.0) < 1e-9, failures);
    }
    GDALClose(dataset);
    return failures;
}

int TestUnfinishedFileIsNotKept() {
    int failures = 0;
    const std::filesystem::path path = ScratchPath("unfinished.gpkg");
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    std::string error;
    {
        GeoPackageWriter writer;
        CHECK(writer.Open(path, error), failures);
        int layer = writer.AddLayer("tops", GeometryType::Point, {{"id", FieldType::Integer}}, "", error);
        CHECK(writer.AddPoint(layer, 1.0, 2.0, {int64_t(1)}), failures);
    }
    CHECK(!std::filesystem::exists(path), failures);
    CHECK(!std::filesystem::exists(ScratchPath("unfinished.partial.gpkg")), failures);

    // a mismatched feature is refused, and the file is not finished
    GeoPackageWriter writer;
    CHECK(writer.Open(path, error), failures);
    int layer = writer.AddLayer("tops", GeometryType::Point, {{"id", FieldType::Integer}}, "", error);
    CHECK(!writer.AddPoint(layer, 1.0, 2.0, {int64_t(1), 2.0}), failures);
    CHECK(!writer.AddPolygon(layer, {}, {int64_t(1)}), failures);
    CHECK(!writer.AddPoint(5, 1.0, 2.0, {int64_t(1)}), failures);
    CHECK(!writer.Close(error), failures);
    CHECK(!error.empty(), failures);
    CHECK(!std::filesystem::exists(path), failures);
    return failures;
}

} // namespace

int RunGeoPackageWriterTests() {
    std::cout << "GeoPackageWriter tests\n";
    int failures = 0;
    failures += TestEveryGeometryType();
    failures += TestUnfinishedFileIsNotKept();
    if (failures == 0) std::cout << "  all passed\n";
    return failures;
}
