#ifndef FUSION_CLI_CRSOPTIONS_H
#define FUSION_CLI_CRSOPTIONS_H

#include "fusion/cli/ArgumentParser.h"
#include "fusion/crs/CoordRef.h"
#include "fusion/crs/CoordTransform.h"
#include "fusion/lidar/LASPointCloud.h"

#include <filesystem>
#include <string>
#include <vector>

namespace fusion::cli {

// The coordinate system options every tool that reads points shares, so each
// tool treats them the same way (the pattern ZTransform uses for /zmult):
//
//   /outcrs:<crs>     the CRS of everything the tool writes. When it is
//                     given, every point cloud is converted to it as it is
//                     read, and so is a ground raster that is in another CRS.
//   /incrs:<crs>      the CRS to assume for every input file (point cloud or
//                     raster), in place of what each file declares; also
//                     supplies one for files that declare none.
//   /dtmcrs:<crs>     the CRS to assume for the /ground elevation raster (the
//                     DTM), in place of what the raster declares.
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
    fusion::crs::CoordRef inCrs;
    fusion::crs::CoordRef dtmCrs;
    bool convertHeights{true};

    static void RegisterOptions(ArgumentParser& parser);

    // Reads the options. Returns false, with error saying which option and
    // why, when one cannot be read.
    static bool FromParser(const ArgumentParser& parser, CrsOptions& options, std::string& error);

    bool HasOutCrs() const { return !outCrs.IsEmpty(); }

    // The setting to give LASReader::SetReprojection and
    // MergedPointCloudReader::Open. Inactive when /outcrs was not given.
    fusion::lidar::Reprojection ToReprojection() const;

    // The same setting with the target CRS given, for a run over many files
    // whose target was chosen by SurveyInputCrs.
    fusion::lidar::Reprojection ToReprojection(const fusion::crs::CoordRef& target) const;

    // The result of looking at the CRS of every input of a run.
    struct InputCrsSurvey {
        // The CRS everything is read in: /outcrs when given, else the CRS
        // the most inputs declare (the first one listed wins a tie). Empty
        // when no input declares one and /outcrs was not given.
        fusion::crs::CoordRef targetCrs;

        // True when any input must be converted: /outcrs differs from at
        // least one input, or the inputs declare different systems or
        // height units. False means every input is read as stored.
        bool isConversionNeeded{false};

        // Inputs that declare no CRS (read as already in the target).
        size_t numWithoutCrs{0};

        // Inputs whose CRS or height unit differs from the target.
        size_t numConverted{0};

        // Why an input cannot be converted to the target; empty when all can.
        std::string error;

        // One or two lines describing the CRS found, the target, and what
        // is converted; empty when nothing is converted.
        std::string summary;
    };

    // Looks at the CRS each input declares (inputCrs holds one entry per
    // input, empty for an input that declares none; /incrs, when given,
    // replaces every entry) and chooses the target CRS.
    InputCrsSurvey SurveyInputCrs(const std::vector<fusion::crs::CoordRef>& inputCrs) const;

    // The CRS each LAS/LAZ file declares, in the order of files (empty for a
    // file that declares none).
    static std::vector<fusion::crs::CoordRef> ReadPointFileCrs(const std::vector<std::filesystem::path>& files);

    // What a tool needs to read a ground raster at points that are in
    // another CRS than the raster.
    struct GroundConversion {
        // From the points' CRS to the raster's CRS; null when the raster
        // needs no conversion.
        const fusion::crs::CoordTransform* pointsToGround{nullptr};

        // Multiply a sampled value by this to bring it to the points' height unit.
        double valueFactor{1.0};

        // The raster's CRS (given by /dtmcrs or declared by the raster).
        fusion::crs::CoordRef groundCrs;

        // One line for the user when a conversion is in use; empty otherwise.
        std::string warning;

        // Why a conversion is needed but cannot be built; empty when fine.
        std::string error;

        bool IsActive() const { return pointsToGround != nullptr; }
    };

    // Decides whether a ground raster must be converted. pointsCrs is the CRS
    // the points are in when the tool reads them (the /outcrs CRS when given,
    // else what the point files declare or /incrs says); groundDeclaredWkt is
    // the CRS the raster declares (may be empty). A conversion is used when
    // both CRSs are known and the horizontal systems or the height units
    // differ; with /noautoz only a horizontal difference counts. When either
    // CRS is unknown nothing is converted and the raster is read as before.
    GroundConversion PrepareGroundConversion(const fusion::crs::CoordRef& pointsCrs,
                                             const std::string& groundDeclaredWkt) const;
};

} // namespace fusion::cli

#endif // FUSION_CLI_CRSOPTIONS_H
