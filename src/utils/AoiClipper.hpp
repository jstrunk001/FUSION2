#pragma once
#ifndef LP_AOICLIPPER_H
#define LP_AOICLIPPER_H

#include <filesystem>
#include <vector>

// Forward declarations — avoids pulling full GDAL headers into every TU
class OGRGeometry;

namespace lazuli {

/// AoiClipper — post-run raster clip pass (Category 13, item 13G)
///
/// After all product handlers have finished, if the AOI Vector clip option is
/// enabled, this class clips every output .tif to the hard AOI polygon boundary
/// (the pre-buffer geometry stored in AoIParameter).
///
/// Workflow for each .tif:
///   1. Write the clip geometry to a temporary GeoPackage cutline file.
///   2. GDALWarp the source .tif with CUTLINE and CROP_TO_CUTLINE=YES to a temp file.
///   3. Rename the temp file over the original (atomic replace).
///
/// This preserves the full metric calculation (which used the buffered geometry)
/// while trimming the final raster to the user's exact polygon boundary.
class AoiClipper {
public:
    /// Clip all .tif files under outFolder using the supplied polygon list.
    /// Each geometry must be in the same CRS as the output rasters.
    /// Logs progress and warnings; never throws.
    static void run(const std::vector<OGRGeometry*>& clipPolys,
                    const std::filesystem::path& outFolder);

private:
    /// Write all polygons to a temporary GeoPackage cutline and return its path.
    /// Returns empty path on failure.
    static std::filesystem::path _writeCutlineGpkg(const std::vector<OGRGeometry*>& polys,
                                                    const std::filesystem::path& tempDir);

    /// Clip a single .tif using GDALWarp with the given cutline file.
    /// Returns true on success.
    static bool _clipTif(const std::filesystem::path& tifPath,
                          const std::filesystem::path& cutlineGpkg);
};

} // namespace lazuli
#endif
