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
    parser.AddOption("incrs",
        "Coordinate system to assume for every input file (point clouds and rasters) instead of the one each file declares (same forms as /outcrs). Also gives one to files that declare none");
    parser.AddOption("dtmcrs",
        "Coordinate system to assume for the /ground elevation raster (the DTM) instead of the one it declares (same forms as /outcrs)");
    parser.AddFlag("noautoz",
        "Do not convert heights between height units (feet to meters, for example) when points are converted to /outcrs or a /ground raster is in another unit than the points; /zmult and /zshift still apply");
}

bool CrsOptions::FromParser(const ArgumentParser& parser, CrsOptions& options, std::string& error) {
    error.clear();
    options = CrsOptions();
    if (!ReadCrsOption(parser, "outcrs", options.outCrs, error)) {
        return false;
    }
    if (!ReadCrsOption(parser, "incrs", options.inCrs, error)) {
        return false;
    }
    if (!ReadCrsOption(parser, "dtmcrs", options.dtmCrs, error)) {
        return false;
    }
    // a flag followed by a bare word is stored as an option by the parser
    options.convertHeights = !(parser.HasFlag("noautoz") || parser.WasExplicit("noautoz"));
    return true;
}

fusion::lidar::Reprojection CrsOptions::ToReprojection() const {
    fusion::lidar::Reprojection reprojection;
    reprojection.target = outCrs;
    reprojection.sourceOverride = inCrs;
    reprojection.convertHeights = convertHeights;
    return reprojection;
}

fusion::lidar::Reprojection CrsOptions::ToReprojection(const fusion::crs::CoordRef& target) const {
    fusion::lidar::Reprojection reprojection;
    reprojection.target = target;
    reprojection.sourceOverride = inCrs;
    reprojection.convertHeights = convertHeights;
    return reprojection;
}

std::vector<fusion::crs::CoordRef> CrsOptions::ReadPointFileCrs(const std::vector<std::filesystem::path>& files) {
    std::vector<fusion::crs::CoordRef> fileCrs;
    for (size_t file_i = 0; file_i < files.size(); ++file_i) {
        std::string problem;
        fusion::crs::CoordRef crs = fusion::crs::CrsFromLasFile(files[file_i], problem);
        fileCrs.push_back(crs);
    }
    return fileCrs;
}

CrsOptions::InputCrsSurvey CrsOptions::SurveyInputCrs(const std::vector<fusion::crs::CoordRef>& inputCrs) const {
    InputCrsSurvey survey;

    // 1. the CRS of each input: /incrs replaces what the inputs declare
    std::vector<fusion::crs::CoordRef> usedCrs = inputCrs;
    if (!inCrs.IsEmpty()) {
        for (size_t input_i = 0; input_i < usedCrs.size(); ++input_i) {
            usedCrs[input_i] = inCrs;
        }
    }

    // 2. group the inputs that declare the same system and height unit
    std::vector<fusion::crs::CoordRef> groupCrs;
    std::vector<size_t> groupCount;
    for (size_t input_i = 0; input_i < usedCrs.size(); ++input_i) {
        if (usedCrs[input_i].IsEmpty()) {
            survey.numWithoutCrs++;
            continue;
        }
        bool is_found = false;
        for (size_t group_j = 0; group_j < groupCrs.size(); ++group_j) {
            if (groupCrs[group_j].SameDefinitionAs(usedCrs[input_i])) {
                groupCount[group_j]++;
                is_found = true;
                break;
            }
        }
        if (!is_found) {
            groupCrs.push_back(usedCrs[input_i]);
            groupCount.push_back(1);
        }
    }

    // 3. the target: /outcrs, else the most common declared CRS
    if (!outCrs.IsEmpty()) {
        survey.targetCrs = outCrs;
    }else if (!groupCrs.empty()) {
        size_t best_group = 0;
        for (size_t group_j = 1; group_j < groupCrs.size(); ++group_j) {
            if (groupCount[group_j] > groupCount[best_group]) {
                best_group = group_j;
            }
        }
        survey.targetCrs = groupCrs[best_group];
    }
    if (survey.targetCrs.IsEmpty()) {
        return survey;
    }

    // 4. count the inputs that differ from the target
    for (size_t input_i = 0; input_i < usedCrs.size(); ++input_i) {
        if (usedCrs[input_i].IsEmpty()) {
            continue;
        }
        bool is_horizontal_different = !usedCrs[input_i].IsConsistentHoriz(survey.targetCrs);
        bool is_unit_different = convertHeights && !usedCrs[input_i].IsConsistentZUnits(survey.targetCrs);
        if (is_horizontal_different || is_unit_different) {
            survey.numConverted++;
            const fusion::crs::CoordTransform& toTarget = fusion::crs::CoordTransform::Get(usedCrs[input_i], survey.targetCrs);
            if (!toTarget.IsValid() && survey.error.empty()) {
                survey.error = "no conversion from " + usedCrs[input_i].Name() + " (" + usedCrs[input_i].Codes()
                               + ") to " + survey.targetCrs.Name() + " (" + survey.targetCrs.Codes() + ") could be built: "
                               + toTarget.Error();
            }
        }
    }
    survey.isConversionNeeded = survey.numConverted > 0;

    // 5. say what was found, when anything is converted or an input declares no CRS
    if (!survey.isConversionNeeded && survey.numWithoutCrs > 0) {
        survey.summary = std::to_string(survey.numWithoutCrs) + " input(s) declare no coordinate system and are read as already in "
                         + survey.targetCrs.Name() + " (" + survey.targetCrs.Codes() + "); give /incrs to say what they are in.";
    }
    if (survey.isConversionNeeded) {
        std::string text = "inputs declare " + std::to_string(groupCrs.size()) + " different coordinate system(s):";
        for (size_t group_j = 0; group_j < groupCrs.size(); ++group_j) {
            text += (group_j == 0 ? " " : "; ") + groupCrs[group_j].Name() + " (" + groupCrs[group_j].Codes()
                    + ") in " + std::to_string(groupCount[group_j]) + " input(s)";
        }
        text += ". " + std::to_string(survey.numConverted) + " input(s) are converted to "
                + survey.targetCrs.Name() + " (" + survey.targetCrs.Codes() + ")"
                + (outCrs.IsEmpty() ? ", the most common system; use /outcrs to choose another" : ", from /outcrs");
        if (survey.numWithoutCrs > 0) {
            text += ". " + std::to_string(survey.numWithoutCrs) + " input(s) declare no coordinate system and are read as already in it";
        }
        text += ".";
        survey.summary = text;
    }
    return survey;
}

CrsOptions::GroundConversion CrsOptions::PrepareGroundConversion(const fusion::crs::CoordRef& pointsCrs,
                                                                 const std::string& groundDeclaredWkt) const {
    GroundConversion conversion;

    // 1. the raster's CRS: /dtmcrs, else what the raster declares
    conversion.groundCrs = dtmCrs;
    if (conversion.groundCrs.IsEmpty() && !groundDeclaredWkt.empty()) {
        std::string problem;
        conversion.groundCrs = fusion::crs::CoordRef::FromText(groundDeclaredWkt, problem);
    }

    // 2. with either CRS unknown there is nothing to compare, so read the raster as before
    //    and say so when only one of the two is known
    if (pointsCrs.IsEmpty() && !conversion.groundCrs.IsEmpty()) {
        conversion.warning = "the inputs declare no coordinate system, so the ground raster (" + conversion.groundCrs.Name()
                             + ") is read at the inputs' own coordinates without any conversion; give /incrs (or /outcrs) if they are in another system.";
        return conversion;
    }
    if (conversion.groundCrs.IsEmpty() && !pointsCrs.IsEmpty()) {
        conversion.warning = "the ground raster declares no coordinate system, so it is read at the inputs' coordinates (" + pointsCrs.Name()
                             + ") without any conversion; give /dtmcrs if it is in another system.";
        return conversion;
    }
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
                         + pointsToGround.Describe() + "). Give /dtmcrs if the raster's CRS is wrong, or /outcrs to"
                         + " choose the output CRS yourself.";
    return conversion;
}

} // namespace fusion::cli
