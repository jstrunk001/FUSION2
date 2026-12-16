#ifndef FUSION_CLI_CRSOPTIONS_H
#define FUSION_CLI_CRSOPTIONS_H

#include "fusion/cli/ArgumentParser.h"
#include "fusion/crs/CoordRef.h"
#include "fusion/crs/CoordTransform.h"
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

    // What a tool needs to read a ground raster at points that are in
    // another CRS than the raster.
    struct GroundConversion {
        // From the points' CRS to the raster's CRS; null when the raster
        // needs no conversion.
        const fusion::crs::CoordTransform* pointsToGround{nullptr};

        // Multiply a sampled value by this to bring it to the points' height unit.
        double valueFactor{1.0};

        // The raster's CRS (given by /groundcrs or declared by the raster).
        fusion::crs::CoordRef groundCrs;

        // One line for the user when a conversion is in use; empty otherwise.
        std::string warning;

        // Why a conversion is needed but cannot be built; empty when fine.
        std::string error;

        bool IsActive() const { return pointsToGround != nullptr; }
    };

    // Decides whether a ground raster must be converted. pointsCrs is the CRS
    // the points are in when the tool reads them (the /outcrs CRS when given,
    // else what the point files declare or /lascrs says); groundDeclaredWkt is
    // the CRS the raster declares (may be empty). A conversion is used when
    // both CRSs are known and the horizontal systems or the height units
    // differ; with /noautoz only a horizontal difference counts. When either
    // CRS is unknown nothing is converted and the raster is read as before.
    GroundConversion PrepareGroundConversion(const fusion::crs::CoordRef& pointsCrs,
                                             const std::string& groundDeclaredWkt) const;
};

} // namespace fusion::cli

#endif // FUSION_CLI_CRSOPTIONS_H
