#pragma once
#ifndef LP_VRTWRITER_H
#define LP_VRTWRITER_H

#include <array>
#include <filesystem>
#include <string>
#include <vector>
#include <utility>

namespace lazuli {

// VrtWriter — Category 7: VRT file generation
//
// writeMosaicVrt: tiles a directory of single-band GeoTIFFs into one seamless VRT.
// writeMultibandVrt: stacks named single-band sources into one multi-band VRT.
//
// Both functions are no-ops (return false) when there are too few valid sources,
// so callers do not need to guard against degenerate cases.
class VrtWriter {
public:
    // Scans tifDir for *.tif files and creates a spatial mosaic VRT at vrtPath.
    // Skips and returns false if fewer than 2 tif files exist in the directory.
    static bool writeMosaicVrt(const std::filesystem::path& vrtPath,
                               const std::filesystem::path& tifDir);

    // Creates a multi-band VRT at vrtPath, one band per entry in bands.
    //   bands[i].first  = band description (shown in QGIS/ArcGIS band list)
    //   bands[i].second = path to a single-band source GeoTIFF
    // All sources must share the same extent, resolution, and CRS.
    //
    // rgbBandNames (optional): names of the bands to tag as Red/Green/Blue so
    // QGIS/ArcGIS open the VRT as a 3-band RGB composite by default. Each slot
    // names a band that must exist in `bands`. If any of the three names is
    // missing from `bands` (or any slot is empty), color interp is skipped —
    // partial RGB assignments are avoided since they confuse GIS renderers.
    //
    // Returns false if fewer than 2 source files exist on disk, or on GDAL error.
    static bool writeMultibandVrt(
        const std::filesystem::path& vrtPath,
        const std::vector<std::pair<std::string, std::filesystem::path>>& bands,
        const std::array<std::string, 3>& rgbBandNames = {"", "", ""});
};

} // namespace lazuli

#endif
