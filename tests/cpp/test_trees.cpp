// Unit tests for fusion::trees: VLM and HighPoints tree-top detection,
// nodata-aware bilinear interpolation, hierarchical-queue watershed
// segmentation, label-raster polygonization (including holes and multi-part
// crowns), McGaughey ray-casting segmentation, and GeoPackage export.
#include "fusion/crs/CoordRef.h"
#include "fusion/trees/TreeDetection.h"
#include "test_assert.h"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using namespace fusion::trees;

constexpr float kNoData = -9999.0f;

std::string UtmWkt() {
    std::string error;
    return fusion::crs::CoordRef::FromText("EPSG:26910", error).WKT();
}

std::filesystem::path ScratchPath(const std::string& name) {
    return std::filesystem::temp_directory_path() / ("fusion_tests_trees_" + name);
}

int TestTreeTopDetection() {
    int failures = 0;

    // 1. Flat 3x3 plateau at 10 m -> HighPoints returns exactly 1 top.
    {
        std::vector<float> data(7 * 7, 1.0f);
        for (int r = 2; r <= 4; ++r) {
            for (int c = 2; c <= 4; ++c) {
                data[r * 7 + c] = 10.0f;
            }
        }
        RasterGrid grid{7, 7, 500000.0, 5000007.0, 1.0, kNoData, &data};
        TreeIdOptions hpOpts;
        hpOpts.method = TreeIdMethod::HighPoints;
        hpOpts.minHeight = 2.0;
        auto hpTops = DetectTreeTops(grid, hpOpts);
        CHECK(hpTops.size() == 1, failures);
        if (!hpTops.empty()) {
            CHECK(std::abs(hpTops[0].height - 10.0) < 1e-5, failures);
        }

        // Below minHeight -> 0 tops.
        hpOpts.minHeight = 15.0;
        CHECK(DetectTreeTops(grid, hpOpts).empty(), failures);
    }

    // 2. All-nodata grid -> 0 tops for both Vlm and HighPoints.
    {
        std::vector<float> data(8 * 8, kNoData);
        RasterGrid grid{8, 8, 0.0, 8.0, 1.0, kNoData, &data};
        TreeIdOptions vlmOpts;
        vlmOpts.method = TreeIdMethod::Vlm;
        CHECK(DetectTreeTops(grid, vlmOpts).empty(), failures);
        TreeIdOptions hpOpts;
        hpOpts.method = TreeIdMethod::HighPoints;
        CHECK(DetectTreeTops(grid, hpOpts).empty(), failures);
    }

    // 3. minDist suppression keeps the taller peak when two peaks are close.
    {
        std::vector<float> data(15 * 15, 1.0f);
        data[5 * 15 + 5] = 18.0f;  // shorter peak
        data[5 * 15 + 8] = 24.0f;  // taller peak, 3 cells away
        data[12 * 15 + 12] = 15.0f; // far peak
        RasterGrid grid{15, 15, 100.0, 115.0, 1.0, kNoData, &data};

        TreeIdOptions hpOpts;
        hpOpts.method = TreeIdMethod::HighPoints;
        hpOpts.minHeight = 2.0;
        hpOpts.minDist = 0.0;
        CHECK(DetectTreeTops(grid, hpOpts).size() == 3, failures);

        hpOpts.minDist = 5.0;
        auto suppressed = DetectTreeTops(grid, hpOpts);
        CHECK(suppressed.size() == 2, failures);
        if (suppressed.size() == 2) {
            CHECK(std::abs(suppressed[0].height - 24.0) < 1e-5, failures);
            CHECK(std::abs(suppressed[1].height - 15.0) < 1e-5, failures);
        }

        // VLM should also detect the taller peak and far peak.
        TreeIdOptions vlmOpts;
        vlmOpts.method = TreeIdMethod::Vlm;
        vlmOpts.minHeight = 2.0;
        vlmOpts.windowA = 0.5;
        vlmOpts.windowB = 0.05;
        auto vlmTops = DetectTreeTops(grid, vlmOpts);
        CHECK(!vlmTops.empty(), failures);
    }

    return failures;
}

int TestBilinearExtract() {
    int failures = 0;
    std::vector<float> data = {
        10.0f, 20.0f,
        30.0f, kNoData
    };
    RasterGrid grid{2, 2, 0.0, 2.0, 1.0, kNoData, &data};

    // Exact cell centers.
    auto ul = BilinearExtract(grid, 0.5, 1.5);
    auto ur = BilinearExtract(grid, 1.5, 1.5);
    auto ll = BilinearExtract(grid, 0.5, 0.5);
    CHECK(ul && std::abs(*ul - 10.0f) < 1e-5f, failures);
    CHECK(ur && std::abs(*ur - 20.0f) < 1e-5f, failures);
    CHECK(ll && std::abs(*ll - 30.0f) < 1e-5f, failures);

    // Midpoint between (0,0)=10 and (0,1)=20.
    auto topMid = BilinearExtract(grid, 1.0, 1.5);
    CHECK(topMid && std::abs(*topMid - 15.0f) < 1e-5f, failures);

    // Center of 4 cells where lr is nodata -> below=30, above=15 -> 22.5.
    auto center = BilinearExtract(grid, 1.0, 1.0);
    CHECK(center && std::abs(*center - 22.5f) < 1e-5f, failures);

    // Outside extent -> nullopt.
    CHECK(!BilinearExtract(grid, -0.1, 1.0).has_value(), failures);
    CHECK(!BilinearExtract(grid, 2.1, 1.0).has_value(), failures);
    CHECK(!BilinearExtract(grid, 1.0, 2.1).has_value(), failures);
    CHECK(!BilinearExtract(grid, 1.0, -0.1).has_value(), failures);
    return failures;
}

int TestWatershedAndHeights() {
    int failures = 0;
    const int cols = 20, rows = 20;
    std::vector<float> data(cols * rows, 0.0f);

    // Two distinct conical crowns separated by a nodata strip.
    auto paintCone = [&](int cr, int cc, float peak, float slope) {
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                float d = std::sqrt(static_cast<float>((r - cr) * (r - cr) + (c - cc) * (c - cc)));
                float h = peak - slope * d;
                if (h > data[r * cols + c]) data[r * cols + c] = h;
            }
        }
    };
    paintCone(5, 5, 16.0f, 3.0f);
    paintCone(15, 14, 22.0f, 4.0f);
    for (int c = 0; c < cols; ++c) data[9 * cols + c] = kNoData;

    RasterGrid grid{cols, rows, 1000.0, 2020.0, 1.0, kNoData, &data};
    TreeIdOptions idOpts;
    idOpts.method = TreeIdMethod::HighPoints;
    idOpts.minHeight = 2.0;
    auto tops = DetectTreeTops(grid, idOpts);
    CHECK(tops.size() == 2, failures);

    WatershedOptions wsOpts;
    wsOpts.minHeight = 2.0;
    wsOpts.binSize = 0.01;
    std::vector<float> crownHeights;
    auto labels = SegmentWatershed(grid, tops, wsOpts, &crownHeights);
    CHECK(labels.size() == static_cast<size_t>(cols * rows), failures);
    CHECK(crownHeights.size() == labels.size(), failures);

    std::unordered_map<int64_t, float> topHeightById;
    for (const auto& t : tops) topHeightById[t.id] = static_cast<float>(t.height);

    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            const size_t idx = static_cast<size_t>(r) * cols + c;
            if (grid.IsValid(r, c) && grid.Value(r, c) >= 2.0f) {
                CHECK(labels[idx] > 0, failures);
                CHECK(std::abs(crownHeights[idx] - topHeightById[labels[idx]]) < 1e-5f, failures);
            } else {
                CHECK(labels[idx] == 0, failures);
                CHECK(crownHeights[idx] == kNoData, failures);
            }
        }
    }

    // Flat CHM exactly at minHeight -> no crash, no bin underflow.
    std::vector<float> flat(5 * 5, 2.0f);
    RasterGrid flatGrid{5, 5, 0.0, 5.0, 1.0, kNoData, &flat};
    auto flatTops = DetectTreeTops(flatGrid, idOpts);
    CHECK(flatTops.size() == 1, failures);
    auto flatLabels = SegmentWatershed(flatGrid, flatTops, wsOpts);
    int labeledCount = 0;
    for (int32_t lbl : flatLabels) if (lbl > 0) ++labeledCount;
    CHECK(labeledCount == 25, failures);
    return failures;
}

int TestVectorizeLabelRaster() {
    int failures = 0;
    const double cellSize = 2.0;

    // 1. Simple 3x2 rectangle (6 pixels -> area 24.0).
    // 2. Donut 3x3 ring with 1-pixel hole in center (8 pixels -> area 32.0, 1 hole).
    // 3. Disconnected two-part label (2 pixels + 1 pixel -> 2 parts, area 12.0).
    const int cols = 12, rows = 10;
    std::vector<int32_t> labels(cols * rows, 0);
    std::vector<float> dummy(cols * rows, 10.0f);
    // Label 1: 3x2 block at rows 1..2, cols 1..3.
    for (int r = 1; r <= 2; ++r)
        for (int c = 1; c <= 3; ++c) labels[r * cols + c] = 1;
    // Label 2: donut at rows 5..7, cols 1..3 missing (6,2).
    for (int r = 5; r <= 7; ++r)
        for (int c = 1; c <= 3; ++c)
            if (!(r == 6 && c == 2)) labels[r * cols + c] = 2;
    // Label 3: two separate parts.
    labels[2 * cols + 8] = 3;
    labels[2 * cols + 9] = 3;
    labels[6 * cols + 9] = 3;

    RasterGrid grid{cols, rows, 500.0, 1020.0, cellSize, kNoData, &dummy};
    std::vector<TreeTop> tops = {
        {1, 1, 2, grid.CellCenterX(2), grid.CellCenterY(1), 15.0, 0.0},
        {2, 5, 2, grid.CellCenterX(2), grid.CellCenterY(5), 20.0, 0.0},
        {3, 2, 8, grid.CellCenterX(8), grid.CellCenterY(2), 12.0, 0.0},
    };

    auto crowns = VectorizeLabelRaster(grid, labels, tops);
    CHECK(crowns.size() == 3, failures);
    if (crowns.size() == 3) {
        // Crown 1: simple rectangle.
        CHECK(crowns[0].id == 1 && crowns[0].pixelCount == 6, failures);
        CHECK(crowns[0].parts.size() == 1 && crowns[0].parts[0].holes.empty(), failures);
        CHECK(std::abs(crowns[0].area - 24.0) < 1e-6, failures);

        // Crown 2: donut with 1 hole.
        CHECK(crowns[1].id == 2 && crowns[1].pixelCount == 8, failures);
        CHECK(crowns[1].parts.size() == 1 && crowns[1].parts[0].holes.size() == 1, failures);
        CHECK(std::abs(crowns[1].area - 32.0) < 1e-6, failures);

        // Crown 3: two disconnected parts.
        CHECK(crowns[2].id == 3 && crowns[2].pixelCount == 3, failures);
        CHECK(crowns[2].parts.size() == 2, failures);
        CHECK(std::abs(crowns[2].area - 12.0) < 1e-6, failures);
    }

    return failures;
}

int TestMcGaugheyAndGeoPackage() {
    int failures = 0;
    const int cols = 25, rows = 25;
    std::vector<float> data(cols * rows, 1.0f);
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            float d = std::sqrt(static_cast<float>((r - 12) * (r - 12) + (c - 12) * (c - 12)));
            float h = 20.0f - 2.5f * d;
            if (h > 1.0f) data[r * cols + c] = h;
        }
    }
    // Put a nodata edge right next to the crown to ensure rays stop cleanly without NaN.
    for (int r = 0; r < rows; ++r) {
        for (int c = 16; c < cols; ++c) {
            data[r * cols + c] = kNoData;
        }
    }

    RasterGrid grid{cols, rows, 500000.0, 5000025.0, 1.0, kNoData, &data};
    TreeIdOptions idOpts;
    idOpts.method = TreeIdMethod::HighPoints;
    idOpts.minHeight = 2.0;
    auto tops = DetectTreeTops(grid, idOpts);
    CHECK(tops.size() == 1, failures);

    // Check both 16 vertices and non-power-of-two 12 vertices across all smooth modes.
    for (int nVerts : {16, 12}) {
        for (auto smooth : {McGaugheySmooth::Fusion, McGaugheySmooth::Simple, McGaugheySmooth::None}) {
            McGaugheyOptions opts;
            opts.numVertices = nVerts;
            opts.smooth = smooth;
            auto crowns = SegmentMcGaughey(grid, tops, opts);
            CHECK(crowns.size() == 1, failures);
            if (!crowns.empty()) {
                CHECK(crowns[0].parts.size() == 1, failures);
                CHECK(crowns[0].parts[0].outer.size() == static_cast<size_t>(nVerts), failures);
                CHECK(std::isfinite(crowns[0].area) && crowns[0].area > 0.0, failures);
                CHECK(std::isfinite(crowns[0].radius) && crowns[0].radius > 0.0, failures);
            }
        }
    }

    // Export both GeoPackages and read them back with GDAL/OGR.
    const std::string wkt = UtmWkt();
    const std::filesystem::path topsPath = ScratchPath("tops.gpkg");
    const std::filesystem::path crownsPath = ScratchPath("crowns.gpkg");
    std::error_code ignored;
    std::filesystem::remove(topsPath, ignored);
    std::filesystem::remove(crownsPath, ignored);

    std::string error;
    CHECK(WriteTreeTopsGeoPackage(topsPath, tops, wkt, error), failures);
    {
        GDALDataset* ds = static_cast<GDALDataset*>(GDALOpenEx(topsPath.string().c_str(), GDAL_OF_VECTOR, nullptr, nullptr, nullptr));
        CHECK(ds != nullptr, failures);
        if (ds) {
            OGRLayer* layer = ds->GetLayerByName("tree_tops");
            CHECK(layer != nullptr && layer->GetFeatureCount() == 1, failures);
            if (layer && layer->GetSpatialRef()) {
                CHECK(std::string(layer->GetSpatialRef()->GetAuthorityCode(nullptr)) == "26910", failures);
            }
            GDALClose(ds);
        }
    }

    McGaugheyOptions mcgOpts;
    auto crowns = SegmentMcGaughey(grid, tops, mcgOpts);
    CHECK(WriteCrownsGeoPackage(crownsPath, crowns, wkt, error), failures);
    {
        GDALDataset* ds = static_cast<GDALDataset*>(GDALOpenEx(crownsPath.string().c_str(), GDAL_OF_VECTOR, nullptr, nullptr, nullptr));
        CHECK(ds != nullptr, failures);
        if (ds) {
            OGRLayer* crownLayer = ds->GetLayerByName("crowns");
            OGRLayer* topLayer = ds->GetLayerByName("tree_tops");
            CHECK(crownLayer != nullptr && crownLayer->GetFeatureCount() == 1, failures);
            CHECK(topLayer != nullptr && topLayer->GetFeatureCount() == 1, failures);
            if (crownLayer) {
                OGRFeatureUniquePtr f(crownLayer->GetNextFeature());
                CHECK(f != nullptr && f->GetGeometryRef() != nullptr, failures);
                if (f && f->GetGeometryRef()) {
                    double ogrArea = f->GetGeometryRef()->toMultiPolygon()->get_Area();
                    CHECK(std::abs(ogrArea - f->GetFieldAsDouble("Area")) < 1e-6, failures);
                }
            }
            GDALClose(ds);
        }
    }

    return failures;
}

} // namespace

int RunTreeDetectionTests() {
    int failures = 0;
    std::cout << "TreeDetection tests\n";
    failures += TestTreeTopDetection();
    failures += TestBilinearExtract();
    failures += TestWatershedAndHeights();
    failures += TestVectorizeLabelRaster();
    failures += TestMcGaugheyAndGeoPackage();
    std::cout << (failures == 0 ? "  all passed\n" : ("  " + std::to_string(failures) + " failure(s)\n"));
    return failures;
}
