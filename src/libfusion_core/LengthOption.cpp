#include "fusion/cli/LengthOption.h"

#include <cctype>
#include <cmath>
#include <cstdio>

namespace fusion::cli {

namespace {
constexpr double kMetersPerFoot = 0.3048;
constexpr double kMetersPerSurveyFoot = 1200.0 / 3937.0;
} // namespace

bool LengthOption::Parse(const std::string& optionName, const std::string& text, LengthOption& length, std::string& error) {
    length = LengthOption();
    const std::string problem = "/" + optionName + ":" + text
        + " is not a positive length; give a number, or a number with a unit such as 10m, 6ft, or 6usft";

    // 1. the number
    size_t numUsed = 0;
    try {
        length.value = std::stod(text, &numUsed);
    } catch (const std::exception&) {
        error = problem;
        return false;
    }
    if (!std::isfinite(length.value) || length.value <= 0.0) {
        error = problem;
        return false;
    }

    // 2. the unit after it, if any
    std::string unit;
    for (char letter : text.substr(numUsed)) {
        if (!std::isspace(static_cast<unsigned char>(letter))) {
            unit.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(letter))));
        }
    }
    if (unit.empty()) {
        return true;
    }
    if (unit == "m") {
        length.metersPerUnit = 1.0;
    }else if (unit == "ft") {
        length.metersPerUnit = kMetersPerFoot;
    }else if (unit == "usft") {
        length.metersPerUnit = kMetersPerSurveyFoot;
    }else{
        error = problem;
        return false;
    }
    length.unitText = unit;
    return true;
}

double LengthOption::InCrsUnits(double crsMetersPerUnit) const {
    // equal units are not divided, so 10 m in a meter system is exactly 10
    if (metersPerUnit <= 0.0 || crsMetersPerUnit <= 0.0 || metersPerUnit == crsMetersPerUnit) {
        return value;
    }
    return value * metersPerUnit / crsMetersPerUnit;
}

std::string LengthOption::Label(double crsMetersPerUnit) const {
    std::string unit = unitText;
    if (unit.empty()) {
        if (std::abs(crsMetersPerUnit - 1.0) < 1e-9) {
            unit = "m";
        }else if (std::abs(crsMetersPerUnit - kMetersPerFoot) < 1e-5) {
            unit = "ft";
        }else{
            unit = "units";
        }
    }
    char number[64];
    std::snprintf(number, sizeof(number), "%g", value);
    return std::string(number) + unit;
}

} // namespace fusion::cli
