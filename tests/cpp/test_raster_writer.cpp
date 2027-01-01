// Tests for writing GeoTIFFs: temporary names, BigTIFF, cloud-optimized
// output, and write errors that GDAL reports only when it closes the file.
#include "fusion/raster/GDALRaster.h"
#include "fusion/raster/RasterFileWriter.h"
#include "test_assert.h"

#include <gdal_priv.h>

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

using fusion::raster::GDALRaster;
using fusion::raster::RasterFileSpec;

std::filesystem::path ScratchPath(const std::string& name) {
    return std::filesystem::temp_directory_path() / ("fusion_tests_raster_" + name);
}

// The version number in a TIFF's first bytes: 42 is classic, 43 is BigTIFF.
int TiffVersion(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    char start[4] = {0, 0, 0, 0};
    in.read(start, 4);
    return static_cast<unsigned char>(start[2]);
}

// Values that LZW cannot make much smaller.
std::vector<float> NoisyValues(size_t count) {
    std::vector<float> values(count);
    uint32_t state = 12345;
    for (float& value : values) {
        state = state * 1664525u + 1013904223u;
        value = static_cast<float>(state) / 7.0f;
    }
    return values;
}

RasterFileSpec TwoBandSpec(int cols, int rows) {
    RasterFileSpec spec;
    spec.cols = cols;
    spec.rows = rows;
    double geotransform[6] = {500000.0, 1.0, 0.0, 5000000.0, 0.0, -1.0};
    std::copy(geotransform, geotransform + 6, spec.geotransform);
    spec.bandNames = {"first", "second"};
    return spec;
}

int TestWrite() {
    int failures = 0;
    std::vector<float> values = NoisyValues(700 * 600);
    auto bandValues = [&](size_t) -> const std::vector<float>& { return values; };
    for (bool isCog : {false, true}) {
        std::filesystem::path path = ScratchPath(isCog ? "cog.tif" : "plain.tif");
        RasterFileSpec spec = TwoBandSpec(700, 600);
        spec.isCog = isCog;
        std::string error;

        // written twice: the second replaces the first
        CHECK(fusion::raster::WriteRasterFile(path, spec, bandValues, error), failures);
        CHECK(fusion::raster::WriteRasterFile(path, spec, bandValues, error), failures);
        CHECK(error.empty(), failures);
        CHECK(!std::filesystem::exists(path.string() + ".partial"), failures);
        CHECK(!std::filesystem::exists(path.string() + ".cog.partial"), failures);
        CHECK(TiffVersion(path) == 42, failures);

        GDALRaster raster;
        std::vector<float> readBack;
        CHECK(raster.Open(path), failures);
        CHECK(raster.ReadBandData(2, readBack) && readBack == values, failures);
        CHECK(raster.GetBandDescription(2) == "second", failures);
        raster.Close();

        GDALDataset* dataset = static_cast<GDALDataset*>(GDALOpen(path.string().c_str(), GA_ReadOnly));
        const char* layout = dataset->GetMetadataItem("LAYOUT", "IMAGE_STRUCTURE");
        CHECK((layout != nullptr && std::string(layout) == "COG") == isCog, failures);
        GDALClose(dataset);
    }

    // a merge of both files, which cover the same area
    std::filesystem::path vrtPath = ScratchPath("both.vrt");
    std::filesystem::path mergedPath = ScratchPath("merged.tif");
    std::string error;
    CHECK(GDALRaster::BuildVRT(vrtPath, {ScratchPath("plain.tif"), ScratchPath("cog.tif")}), failures);
    CHECK(fusion::raster::MergeRasterFile(vrtPath, mergedPath, false, error), failures);
    CHECK(error.empty(), failures);
    GDALRaster merged;
    std::vector<float> mergedValues;
    CHECK(merged.Open(mergedPath) && merged.ReadBandData(1, mergedValues) && mergedValues == values, failures);
    return failures;
}

int TestBigTiff() {
    int failures = 0;
    // 30,000 x 20,000 Float32 is 2.2 GB before compression. No values are
    // written, and closing fills the file with the missing value, which
    // compresses to a few MB.
    std::filesystem::path path = ScratchPath("big.tif");
    GDALRaster raster;
    CHECK(raster.Create(path, 30000, 20000, 1), failures);
    CHECK(raster.Close(), failures);
    CHECK(TiffVersion(path) == 43, failures);
    std::filesystem::remove(path);
    return failures;
}

int TestWriteErrors() {
    int failures = 0;
    std::vector<float> values = NoisyValues(700 * 600);

    // 1. an in-memory file GDAL limits to 300,000 bytes stands in for a full
    //    disk. The raster is small enough to stay in GDAL's memory, so the
    //    error may come from the write or only from closing.
    GDALRaster raster;
    CPLPushErrorHandler(CPLQuietErrorHandler);
    bool isCreated = raster.Create("/vsimem/fusion_full_disk||maxlength=300000||.tif", 700, 600, 2);
    CHECK(isCreated, failures);
    bool isWritten = raster.WriteBandData(1, values) && raster.WriteBandData(2, values);
    bool isClosed = raster.Close();
    CPLPopErrorHandler();
    std::cout << "  full-disk stand-in: writes " << (isWritten ? "succeeded" : "failed")
              << ", close " << (isClosed ? "succeeded" : "failed") << "\n";
    CHECK(!isClosed, failures);

    // 2. a folder that does not exist, and a name taken by a folder
    std::string error;
    auto bandValues = [&](size_t) -> const std::vector<float>& { return values; };
    std::filesystem::path missingFolder = ScratchPath("no_such_folder") / "a.tif";
    CPLPushErrorHandler(CPLQuietErrorHandler);
    CHECK(!fusion::raster::WriteRasterFile(missingFolder, TwoBandSpec(700, 600), bandValues, error), failures);
    CHECK(error.find("a.tif") != std::string::npos, failures);
    std::filesystem::path takenName = ScratchPath("taken.tif");
    std::filesystem::create_directories(takenName / "inside");
    error.clear();
    CHECK(!fusion::raster::WriteRasterFile(takenName, TwoBandSpec(700, 600), bandValues, error), failures);
    CHECK(!error.empty(), failures);
    CPLPopErrorHandler();
    return failures;
}

} // namespace

int RunRasterWriterTests() {
    std::cout << "Raster writer tests\n";
    int failures = 0;
    failures += TestWrite();
    failures += TestBigTiff();
    failures += TestWriteErrors();
    std::cout << "  " << failures << " failure(s)\n";
    return failures;
}
