#ifndef FUSION_CLI_LENGTHOPTION_H
#define FUSION_CLI_LENGTHOPTION_H

#include <string>

namespace fusion::cli {

// A length given on the command line, such as a cell size. A plain number
// ("/cellsize:10") is in the units of the output coordinate system, as in
// gridmetrics. A unit may follow it: "10m" (meters), "6ft" (international
// feet), or "6usft" (US survey feet), and the length is then converted to the
// units of the coordinate system.
struct LengthOption {
    double value{0.0};
    double metersPerUnit{0.0};   // 0 when no unit was given
    std::string unitText;        // "m", "ft", "usft", or empty

    // Reads text. Returns false, with error saying why, when it is not a
    // positive number with an optional unit.
    static bool Parse(const std::string& optionName, const std::string& text, LengthOption& length, std::string& error);

    // The length in the coordinate system's units. crsMetersPerUnit is the
    // length of one coordinate unit in meters.
    double InCrsUnits(double crsMetersPerUnit) const;

    // A short name for file names and messages: "10m", "6ft". A length with no
    // unit takes the coordinate system's own: "m", "ft", or "units".
    std::string Label(double crsMetersPerUnit) const;
};

} // namespace fusion::cli

#endif // FUSION_CLI_LENGTHOPTION_H
