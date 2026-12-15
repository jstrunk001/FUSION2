#ifndef FUSION_CLI_CRSOPTIONS_H
#define FUSION_CLI_CRSOPTIONS_H

#include "fusion/cli/ArgumentParser.h"
#include "fusion/crs/CoordRef.h"
#include "fusion/lidar/LASPointCloud.h"

#include <string>

namespace fusion::cli {

// The coordinate system options every tool that reads points shares, so each
// tool treats them the same way (the pattern ZTransform uses for /zmult):
//
//   /outcrs:<crs>     the CRS of everything the tool writes. When it is
//                     given, every point cloud is converted to it as it is
//                     read, and so is a ground raster that is in another CRS.
//   /lascrs:<crs>     the CRS to assume for every point cloud file, in place
//                     of what each header declares; also supplies one for
//                     files that declare none.
//   /groundcrs:<crs>  the CRS to assume for the ground raster, in place of
//                     what the raster declares.
//   /noautoz          do not convert heights between height units. Without
//                     this, heights are multiplied by the unit ratio
//                     (feet to meters, say) whenever both units are known.
//
// <crs> is an EPSG code ("EPSG:32610", or "EPSG:26910+5703" with a vertical
// part), WKT, the path of a .prj file, or the path of a raster, vector, or
// LAS/LAZ file whose own CRS is used.
//
// With none of these options given, nothing is converted and the tools
// behave as they always have.
struct CrsOptions {
    fusion::crs::CoordRef outCrs;
    fusion::crs::CoordRef lasCrs;
    fusion::crs::CoordRef groundCrs;
    bool convertHeights{true};

    static void RegisterOptions(ArgumentParser& parser);

    // Reads the options. Returns false, with error saying which option and
    // why, when one cannot be read.
    static bool FromParser(const ArgumentParser& parser, CrsOptions& options, std::string& error);

    bool HasOutCrs() const { return !outCrs.IsEmpty(); }

    // The setting to give LASReader::SetReprojection and
    // MergedPointCloudReader::Open. Inactive when /outcrs was not given.
    fusion::lidar::Reprojection ToReprojection() const;
};

} // namespace fusion::cli

#endif // FUSION_CLI_CRSOPTIONS_H
