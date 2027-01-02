#ifndef FUSION_CRS_LASCRS_H
#define FUSION_CRS_LASCRS_H

#include "fusion/crs/CoordRef.h"
#include "fusion/lidar/LASPointCloud.h"

#include <filesystem>
#include <string>

namespace fusion::crs {

// The coordinate system a LAS/LAZ file declares in its header.
//
// Newer files (LAS 1.4, and many 1.2/1.3 files) carry it as OGC WKT in a
// "LASF_Projection" record, before the points or (LAS 1.4) after them. Older files carry GeoTIFF keys instead; the
// common case there, an EPSG code for the projected system (key 3072), for
// the geographic system (key 2048), and for the vertical system (key 4096),
// is read, together with the vertical unit (key 4099). Keys that define a
// projection by its parameters instead of an EPSG code are not read.
//
// Returns an empty CoordRef when the file declares nothing (problem stays
// empty) or when it declares something that could not be read (problem says
// what). A caller that gets an empty CoordRef treats the file's coordinates
// as already being in the output system and says so once.
CoordRef CrsFromLasHeader(const fusion::lidar::LASHeaderInfo& header, std::string& problem);

// The WKT to write into rasters and tables made from a LAS/LAZ file, and to
// take its units from: the file's own WKT when it has one, otherwise the WKT of
// the system its GeoTIFF keys name. Empty when the file declares no readable
// system. Use this, not header.projectionWKT, for anything but copying a LAS
// header: projectionWKT is empty for files that hold only GeoTIFF keys.
std::string OutputWktFromLasHeader(const fusion::lidar::LASHeaderInfo& header);

// Opens a LAS/LAZ file only to read its header's CRS (see above).
CoordRef CrsFromLasFile(const std::filesystem::path& path, std::string& problem);

} // namespace fusion::crs

#endif // FUSION_CRS_LASCRS_H
