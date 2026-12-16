#include "fusion/cli/CrsOptions.h"

#include "fusion/crs/LasCrs.h"

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace fusion::cli {

namespace {

bool EndsWithPointCloudExtension(const std::string& text) {
    std::string extension = std::filesystem::path(text).extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension == ".las" || extension == ".laz";
}

// Reads one CRS option. A missing option leaves crs empty and succeeds.
bool ReadCrsOption(const ArgumentParser& parser, const std::string& name, fusion::crs::CoordRef& crs,
                   std::string& error) {
    std::optional<std::string> text = parser.GetOption(name);
    if (!text.has_value() || text->empty()) {
        return true;
    }

    // a LAS/LAZ file supplies the CRS its header declares
    std::error_code fileError;
    if (EndsWithPointCloudExtension(*text) && std::filesystem::is_regular_file(*text, fileError)) {
        std::string problem;
        crs = fusion::crs::CrsFromLasFile(*text, problem);
        if (crs.IsEmpty()) {
            error = "/" + name + ": " + *text + " declares no readable coordinate system"
                    + (problem.empty() ? std::string() : " (" + problem + ")");
            return false;
        }
        return true;
    }

    std::string problem;
    crs = fusion::crs::CoordRef::FromText(*text, problem);
    if (crs.IsEmpty()) {
        error = "/" + name + ": " + problem;
        return false;
    }
    return true;
}

} // namespace

void CrsOptions::RegisterOptions(ArgumentParser& parser) {
    parser.AddOption("outcrs",
        "Coordinate system of the output: an EPSG code such as EPSG:32610, WKT, a .prj file, or a raster/LAS file whose CRS to use. Points (and a ground raster in another CRS) are converted to it while processing. Without it nothing is converted");
    parser.AddOption("lascrs",
        "Coordinate system to assume for every point cloud file instead of the one in its header (same forms as /outcrs). Also gives one to files that declare none");
    parser.AddOption("groundcrs",
        "Coordinate system to assume for the /ground raster instead of the one it declares (same forms as /outcrs)");
    parser.AddFlag("noautoz",
        "Do not convert heights between height units (feet to meters, for example) when points are converted to /outcrs or a /ground raster is in another unit than the points; /zmult and /zshift still apply");
}

bool CrsOptions::FromParser(const ArgumentParser& parser, CrsOptions& options, std::string& error) {
    error.clear();
    options = CrsOptions();
    if (!ReadCrsOption(parser, "outcrs", options.outCrs, error)) {
        return false;
    }
    if (!ReadCrsOption(parser, "lascrs", options.lasCrs, error)) {
        return false;
    }
    if (!ReadCrsOption(parser, "groundcrs", options.groundCrs, error)) {
        return false;
    }
    // a flag followed by a bare word is stored as an option by the parser
    options.convertHeights = !(parser.HasFlag("noautoz") || parser.WasExplicit("noautoz"));
    return true;
}

fusion::lidar::Reprojection CrsOptions::ToReprojection() const {
    fusion::lidar::Reprojection reprojection;
    reprojection.target = outCrs;
    reprojection.sourceOverride = lasCrs;
    reprojection.convertHeights = convertHeights;
    return reprojection;
}

CrsOptions::GroundConversion CrsOptions::PrepareGroundConversion(const fusion::crs::CoordRef& pointsCrs,
                                                                 const std::string& groundDeclaredWkt) const {
    GroundConversion conversion;

    // 1. the raster's CRS: /groundcrs, else what the raster declares
    conversion.groundCrs = groundCrs;
    if (conversion.groundCrs.IsEmpty() && !groundDeclaredWkt.empty()) {
        std::string problem;
        conversion.groundCrs = fusion::crs::CoordRef::FromText(groundDeclaredWkt, problem);
    }

    // 2. with either CRS unknown there is nothing to compare, so read the raster as before
    if (pointsCrs.IsEmpty() || conversion.groundCrs.IsEmpty()) {
        return conversion;
    }

    // 3. do the horizontal systems or the height units differ
    bool is_horizontal_different = !conversion.groundCrs.IsConsistentHoriz(pointsCrs);
    bool is_unit_different = convertHeights && !conversion.groundCrs.IsConsistentZUnits(pointsCrs);
    if (!is_horizontal_different && !is_unit_different) {
        return conversion;
    }

    // 4. build the transform from the points' CRS to the raster's CRS
    const fusion::crs::CoordTransform& pointsToGround = fusion::crs::CoordTransform::Get(pointsCrs, conversion.groundCrs);
    if (!pointsToGround.IsValid()) {
        conversion.error = "the ground raster is in " + conversion.groundCrs.Name() + " (" + conversion.groundCrs.Codes()
                           + ") and the points are in " + pointsCrs.Name() + " (" + pointsCrs.Codes()
                           + "), and no conversion between them could be built: " + pointsToGround.Error();
        return conversion;
    }

    // 5. the factor that brings the raster's heights to the points' height unit
    if (convertHeights && pointsToGround.NeedsZConversion() && pointsToGround.ZFactor() > 0.0) {
        conversion.valueFactor = 1.0 / pointsToGround.ZFactor();
    }

    // 6. say what is being done
    conversion.pointsToGround = &pointsToGround;
    conversion.warning = "the ground raster is in " + conversion.groundCrs.Name() + " (" + conversion.groundCrs.Codes()
                         + ") but the points are in " + pointsCrs.Name() + " (" + pointsCrs.Codes()
                         + "); each point is converted to the raster's coordinates for the ground lookup ("
                         + pointsToGround.Describe() + "). Give /groundcrs if the raster's CRS is wrong, or /outcrs to"
                         + " choose the output CRS yourself.";
    return conversion;
}

} // namespace fusion::cli
