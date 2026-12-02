#include "fusion/metrics/HeightRounding.h"

#include <ogr_spatialref.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>

#ifndef FUSION2_VERSION
#define FUSION2_VERSION "unknown"
#endif

namespace fusion::metrics {

namespace {

constexpr int kMultiplierMeters = 50;  // 2 cm step
constexpr int kMultiplierFeet = 16;    // 1/16 ft step (8 steps per 0.5 ft mode bin)

// Lowercases a string for case-insensitive comparison
std::string ToLower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// Maps a /zunits value to "m" or "ft"; returns an empty string for anything else
std::string NormalizeUnitsName(const std::string& unitsText) {
    std::string unitsLower = ToLower(unitsText);
    if (unitsLower == "m" || unitsLower == "meter" || unitsLower == "meters" || unitsLower == "metre" || unitsLower == "metres") {
        return "m";
    }
    if (unitsLower == "ft" || unitsLower == "foot" || unitsLower == "feet" || unitsLower == "usft" || unitsLower == "us-ft") {
        return "ft";
    }
    return "";
}

// Escapes a string for a JSON string value
std::string JsonEscape(const std::string& text) {
    std::ostringstream escaped;
    for (char c : text) {
        switch (c) {
            case '\\': escaped << "\\\\"; break;
            case '"': escaped << "\\\""; break;
            case '\n': escaped << "\\n"; break;
            case '\r': escaped << "\\r"; break;
            case '\t': escaped << "\\t"; break;
            default: escaped << c; break;
        }
    }
    return escaped.str();
}

// The current time in UTC as an ISO 8601 string
std::string UtcTimestamp() {
    std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm utcTime{};
#if defined(_WIN32)
    gmtime_s(&utcTime, &now);
#else
    gmtime_r(&now, &utcTime);
#endif
    std::ostringstream stamp;
    stamp << std::put_time(&utcTime, "%Y-%m-%dT%H:%M:%SZ");
    return stamp.str();
}

} // namespace

bool ResolveHeightRounding(bool isExact, const std::string& zunitsOption, const std::string& projectionWKT,
                           HeightRounding& rounding, std::string& errorMessage) {
    rounding = HeightRounding{};

    // 1. /zunits must name meters or feet when given
    std::string zunits;
    if (!zunitsOption.empty()) {
        zunits = NormalizeUnitsName(zunitsOption);
        if (zunits.empty()) {
            errorMessage = "/zunits must be m or ft, not '" + zunitsOption + "'.";
            return false;
        }
    }

    // 2. /zexact turns rounding off
    if (isExact) {
        rounding.disabledReason = "/zexact was given";
        return true;
    }

    // 3. units from /zunits, otherwise from the linear unit of a projected CRS
    std::string units = zunits;
    std::string unitsSource = "/zunits";
    if (units.empty() && !projectionWKT.empty()) {
        OGRSpatialReference spatialRef;
        if (spatialRef.importFromWkt(projectionWKT.c_str()) == OGRERR_NONE && spatialRef.IsProjected()) {
            const char* unitName = nullptr;
            double metersPerUnit = spatialRef.GetLinearUnits(&unitName);
            bool isMeters = std::abs(metersPerUnit - 1.0) < 1e-9;
            bool isFeet = std::abs(metersPerUnit - 0.3048) < 1e-6 || std::abs(metersPerUnit - 1200.0 / 3937.0) < 1e-6;
            if (isMeters) {
                units = "m";
            } else if (isFeet) {
                units = "ft";
            }
            unitsSource = std::string("CRS linear unit (") + (unitName ? unitName : "unnamed") + ")";
        }
    }
    if (units.empty()) {
        rounding.disabledReason = "the height units are unknown: the input has no projected CRS in meters or feet, and /zunits was not given";
        return true;
    }

    // 4. the multiplier for those units
    rounding.isEnabled = true;
    rounding.units = units;
    rounding.unitsSource = unitsSource;
    rounding.multiplier = (units == "m") ? kMultiplierMeters : kMultiplierFeet;
    return true;
}

void SortRoundedHeights(std::vector<float>& heights, int multiplier) {
    const size_t numHeights = heights.size();
    if (numHeights < 2) {
        return;
    }

    // 1. each height's step number, and the lowest and highest; a rounded
    //    height sits in the middle of its step, so floor() finds the step
    thread_local std::vector<int64_t> stepNumbers;
    stepNumbers.resize(numHeights);
    int64_t stepMin = INT64_MAX;
    int64_t stepMax = INT64_MIN;
    for (size_t i = 0; i < numHeights; ++i) {
        int64_t step = static_cast<int64_t>(std::floor(static_cast<double>(heights[i]) * multiplier));
        stepNumbers[i] = step;
        stepMin = std::min(stepMin, step);
        stepMax = std::max(stepMax, step);
    }

    // 2. count the heights on each step when the span of steps is not much
    //    larger than the number of heights; otherwise sort the step numbers
    const uint64_t numSteps = static_cast<uint64_t>(stepMax - stepMin) + 1;
    const uint64_t maxCountedSteps = 4 * static_cast<uint64_t>(numHeights) + 4096;
    if (numSteps <= maxCountedSteps) {
        // A. count the heights on each step
        thread_local std::vector<uint32_t> stepCounts;
        stepCounts.assign(static_cast<size_t>(numSteps), 0);
        for (size_t i = 0; i < numHeights; ++i) {
            stepCounts[static_cast<size_t>(stepNumbers[i] - stepMin)]++;
        }

        // B. write the heights back in step order, each as Round() produced it
        size_t writeIdx = 0;
        for (uint64_t k = 0; k < numSteps; ++k) {
            uint32_t count = stepCounts[static_cast<size_t>(k)];
            if (count == 0) {
                continue;
            }
            double stepNumber = static_cast<double>(stepMin + static_cast<int64_t>(k));
            float height = static_cast<float>((stepNumber + 0.5) / multiplier);
            std::fill(heights.begin() + writeIdx, heights.begin() + writeIdx + count, height);
            writeIdx += count;
        }
    } else {
        // C. sort the step numbers and write the heights back in that order
        std::sort(stepNumbers.begin(), stepNumbers.end());
        for (size_t i = 0; i < numHeights; ++i) {
            heights[i] = static_cast<float>((static_cast<double>(stepNumbers[i]) + 0.5) / multiplier);
        }
    }
}

bool WriteHeightRoundingMetadata(const std::filesystem::path& metaPath, const HeightRounding& rounding,
                                 const std::string& toolName, const std::string& commandLine,
                                 const std::vector<std::filesystem::path>& outputPaths) {
    std::ofstream metaFile(metaPath);
    if (!metaFile) {
        return false;
    }

    // 1. the run
    metaFile << "{\n";
    metaFile << "  \"tool\": \"" << JsonEscape(toolName) << "\",\n";
    metaFile << "  \"fusion2_version\": \"" << JsonEscape(FUSION2_VERSION) << "\",\n";
    metaFile << "  \"created_utc\": \"" << UtcTimestamp() << "\",\n";
    metaFile << "  \"command_line\": \"" << JsonEscape(commandLine) << "\",\n";
    metaFile << "  \"outputs\": [";
    for (size_t i = 0; i < outputPaths.size(); ++i) {
        metaFile << (i == 0 ? "" : ", ") << "\"" << JsonEscape(outputPaths[i].filename().string()) << "\"";
    }
    metaFile << "],\n";

    // 2. the height rounding
    metaFile << "  \"height_rounding\": {\n";
    metaFile << "    \"enabled\": " << (rounding.isEnabled ? "true" : "false") << ",\n";
    if (rounding.isEnabled) {
        std::ostringstream stepText;
        stepText << std::setprecision(10) << rounding.Step();
        metaFile << "    \"units\": \"" << rounding.units << "\",\n";
        metaFile << "    \"units_source\": \"" << JsonEscape(rounding.unitsSource) << "\",\n";
        metaFile << "    \"multiplier\": " << rounding.multiplier << ",\n";
        metaFile << "    \"step\": " << stepText.str() << ",\n";
        metaFile << "    \"rule\": \"height = (floor(height * " << rounding.multiplier << ") + 0.5) / " << rounding.multiplier
                 << ", the middle of the step the height falls in, in output units, after /ground, /zmult, and /zshift\",\n";
        metaFile << "    \"max_change_per_height\": \"half a step (" << rounding.Step() / 2.0 << " " << rounding.units << ")\",\n";
        metaFile << "    \"mode_bins\": \"each 0.5-unit elev_mode bin is a whole number of steps, so no height changes bin and elev_mode is the same as unrounded\",\n";
        metaFile << "    \"affects\": \"the height-distribution metrics: elev_* bands and columns, elev_profile_area, allabovemean, allabovemode, afabovemean, afabovemode\",\n";
        metaFile << "    \"not_affected\": \"/minht, /heightcut, /strata, and /outlier compare unrounded heights, so canopy_cover, point_density, return counts, and stratum counts are unchanged; intensity and spectral bands are not rounded\",\n";
        metaFile << "    \"opt_out\": \"/zexact\"\n";
    } else {
        metaFile << "    \"reason\": \"" << JsonEscape(rounding.disabledReason) << "\",\n";
        metaFile << "    \"note\": \"heights were used unrounded; give /zunits:m or /zunits:ft to round them\"\n";
    }
    metaFile << "  }\n";
    metaFile << "}\n";
    return static_cast<bool>(metaFile);
}

} // namespace fusion::metrics
