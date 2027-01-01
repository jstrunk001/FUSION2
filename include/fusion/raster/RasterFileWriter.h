#ifndef FUSION_RASTER_RASTERFILEWRITER_H
#define FUSION_RASTER_RASTERFILEWRITER_H

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace fusion::raster {

// What to write into one Float32 GeoTIFF.
struct RasterFileSpec {
    int cols{0};
    int rows{0};
    std::string projectionWKT;
    double geotransform[6]{0.0, 1.0, 0.0, 0.0, 0.0, -1.0};
    double noDataValue{-9999.0};
    std::vector<std::string> bandNames; // one per band, in band order
    bool isCog{false};                  // write a cloud-optimized GeoTIFF
};

// Writes a whole GeoTIFF under the temporary name <path>.partial and renames
// it to path once every band is on disk, so a file with the final name is
// always complete. bandValues(i) returns the cols x rows values of band i
// (counted from 0), row by row from the top; it is called once per band, in
// order, and its result is used before the next call.
//
// Returns false, with error saying what failed, when the file cannot be
// created, a band cannot be written, GDAL reports a write error while
// closing the file (a full disk often shows up only then), or the finished
// file cannot be given its name. A file already at path is then left as it was.
bool WriteRasterFile(const std::filesystem::path& path, const RasterFileSpec& spec,
                     const std::function<const std::vector<float>&(size_t bandIndex)>& bandValues,
                     std::string& error);

// Writes the raster at sourcePath (such as a VRT over tiles) to one
// compressed GeoTIFF at path, with the same temporary name and checks.
bool MergeRasterFile(const std::filesystem::path& sourcePath, const std::filesystem::path& path, bool isCog,
                     std::string& error);

} // namespace fusion::raster

#endif // FUSION_RASTER_RASTERFILEWRITER_H
