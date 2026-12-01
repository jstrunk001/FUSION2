#ifndef FUSION_METRICS_HEIGHT_ROUNDING_H
#define FUSION_METRICS_HEIGHT_ROUNDING_H

#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace fusion::metrics {

// Rounds heights to a fixed step before the height-distribution metrics
// (elev_* bands) are computed. A height h becomes round(h * multiplier) /
// multiplier, in the output vertical units (after /ground, /zmult, and
// /zshift):
//   meters: multiplier 50, a 2 cm step
//   feet:   multiplier 15, a 1/15 ft step (about 2 cm)
// Each height moves by at most half a step (1 cm). Rounded heights are whole
// numbers of steps, so each cell's heights can be put in order by counting
// how many fall on each step instead of a general sort, which is the
// slowest part of the metric computation. /zexact turns rounding off.
struct HeightRounding {
    bool isEnabled = false;
    int multiplier = 1;            // steps per output unit
    std::string units;             // "m" or "ft" when enabled
    std::string unitsSource;       // where the units came from: "/zunits" or the CRS
    std::string disabledReason;    // why rounding is off, when it is

    // The rounded height, or the height itself when rounding is off
    float Round(double height) const {
        if (!isEnabled) {
            return static_cast<float>(height);
        }
        double steps = std::llround(height * multiplier);
        return static_cast<float>(steps / multiplier);
    }

    // The step in output units (0.02 m or 1/15 ft)
    double Step() const {
        return 1.0 / multiplier;
    }
};

// Chooses the rounding for a run.
//   isExact:         /zexact was given; rounding is off
//   zunitsOption:    the /zunits value ("m" or "ft", or empty when not given)
//   projectionWKT:   the CRS of the input, used when /zunits is not given
// The units are those of the output heights. /zunits overrides the CRS,
// which is needed when heights are not in the CRS's linear unit (for
// example NAIP-CHM stores centimeters in a CRS measured in meters; with
// /zmult:0.01 the output is meters). Without /zunits and without a CRS in
// meters or feet, rounding is off. Returns false, with errorMessage set,
// when /zunits has a value other than m or ft.
bool ResolveHeightRounding(bool isExact, const std::string& zunitsOption, const std::string& projectionWKT,
                           HeightRounding& rounding, std::string& errorMessage);

// Puts heights produced by HeightRounding::Round() in ascending order, in
// place, by counting how many fall on each step. Falls back to sorting the
// integer step numbers when a cell's heights span many more steps than it
// holds heights. The result is the same as std::sort on the same values.
void SortRoundedHeights(std::vector<float>& heights, int multiplier);

// Writes a JSON file describing the height rounding of a run, so the
// outputs can be interpreted later: whether heights were rounded, the
// units and where they came from, the multiplier and step, which outputs
// it affects, and how to turn it off.
bool WriteHeightRoundingMetadata(const std::filesystem::path& metaPath, const HeightRounding& rounding,
                                 const std::string& toolName, const std::string& commandLine,
                                 const std::vector<std::filesystem::path>& outputPaths);

} // namespace fusion::metrics

#endif // FUSION_METRICS_HEIGHT_ROUNDING_H
