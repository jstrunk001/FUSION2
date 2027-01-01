#include "fusion/raster/RasterFileWriter.h"

#include "fusion/raster/GDALRaster.h"

#include <cpl_error.h>

namespace fusion::raster {

namespace {

// GDAL's own words for the last failure on this thread, in parentheses.
std::string GdalReason() {
    std::string reason = CPLGetLastErrorMsg();
    return reason.empty() ? std::string() : " (" + reason + ")";
}

void RemoveIfPresent(const std::filesystem::path& path) {
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
}

std::filesystem::path WithSuffix(const std::filesystem::path& path, const std::string& suffix) {
    std::filesystem::path named = path;
    named += suffix;
    return named;
}

// Turns a complete temporary GeoTIFF into the final file, converting it to a
// cloud-optimized GeoTIFF first when asked.
bool FinishFile(const std::filesystem::path& partialPath, const std::filesystem::path& path, bool isCog,
                std::string& error) {
    std::filesystem::path finishedPath = partialPath;

    // 1. convert, also under a temporary name
    if (isCog) {
        std::filesystem::path cogPath = WithSuffix(path, ".cog.partial");
        CPLErrorReset();
        if (!GDALRaster::ConvertToCOG(partialPath, cogPath)) {
            error = "could not convert " + path.string() + " to a cloud-optimized GeoTIFF" + GdalReason();
            RemoveIfPresent(cogPath);
            RemoveIfPresent(partialPath);
            return false;
        }
        RemoveIfPresent(partialPath);
        finishedPath = cogPath;
    }

    // 2. replace any older file, along with the statistics file that
    //    describes the older one
    std::error_code renameError;
    std::filesystem::rename(finishedPath, path, renameError);
    if (renameError) {
        error = "could not rename " + finishedPath.string() + " to " + path.string() + " (" + renameError.message() + ")";
        return false;
    }
    RemoveIfPresent(WithSuffix(path, ".aux.xml"));
    return true;
}

} // namespace

bool WriteRasterFile(const std::filesystem::path& path, const RasterFileSpec& spec,
                     const std::function<const std::vector<float>&(size_t bandIndex)>& bandValues,
                     std::string& error) {
    std::filesystem::path partialPath = WithSuffix(path, ".partial");

    // 1. create the file
    CPLErrorReset();
    GDALRaster raster;
    if (!raster.Create(partialPath, spec.cols, spec.rows, static_cast<int>(spec.bandNames.size()), "Float32", "GTiff",
                       spec.projectionWKT, spec.geotransform, spec.noDataValue)) {
        error = "could not create " + path.string() + GdalReason();
        return false;
    }

    // 2. write the bands
    for (size_t band_i = 0; band_i < spec.bandNames.size(); ++band_i) {
        int bandNumber = static_cast<int>(band_i) + 1;
        raster.SetBandDescription(bandNumber, spec.bandNames[band_i]);
        if (!raster.WriteBandData(bandNumber, bandValues(band_i))) {
            error = "could not write band " + std::to_string(bandNumber) + " of " + path.string() + GdalReason();
            raster.Close();
            RemoveIfPresent(partialPath);
            return false;
        }
    }

    // 3. close it, which writes whatever GDAL still held in memory
    if (!raster.Close()) {
        error = "could not finish writing " + path.string() + GdalReason();
        RemoveIfPresent(partialPath);
        return false;
    }
    return FinishFile(partialPath, path, spec.isCog, error);
}

bool MergeRasterFile(const std::filesystem::path& sourcePath, const std::filesystem::path& path, bool isCog,
                     std::string& error) {
    std::filesystem::path partialPath = WithSuffix(path, ".partial");
    CPLErrorReset();
    if (!GDALRaster::MergeVRTToGeoTIFF(sourcePath, partialPath)) {
        error = "could not merge " + sourcePath.string() + " into " + path.string() + GdalReason();
        RemoveIfPresent(partialPath);
        return false;
    }
    return FinishFile(partialPath, path, isCog, error);
}

} // namespace fusion::raster
