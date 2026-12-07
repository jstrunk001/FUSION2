#ifndef FUSION_METRICS_HEIGHT_ROUNDING_H
#define FUSION_METRICS_HEIGHT_ROUNDING_H

#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace fusion::metrics {

// Rounds heights to a fixed step before the height-distribution metrics
// (elev_* bands) are computed. A height h becomes the middle of the step it
// falls in, (floor(h * multiplier) + 0.5) / multiplier, in the output
// vertical units (after /ground, /zmult, and /zshift):
//   meters: multiplier 50, a 2 cm step
//   feet:   multiplier 16, a 1/16 ft step (about 1.9 cm)
// Each height moves by at most half a step (1 cm). Rounded heights fall on
// a fixed set of values, one per step, so each cell's heights can be put in
// order by counting how many fall in each step instead of a general sort,
// which is the slowest part of the metric computation. /zexact turns
// rounding off.
//
// Why the middle of the step: elev_mode is the most common 0.5-unit bin.
// A 0.5 m bin is exactly 25 steps of 2 cm, and a 0.5 ft bin exactly 8 steps
// of 1/16 ft, so a step never straddles a bin edge, and moving a height to
// the middle of its own step never moves it to another bin. The mode is
// therefore the same as without rounding. Rounding to the nearest step
// instead would move heights just below a bin edge onto the edge, into the
// next bin, and could change which of two nearly tied bins is the mode.
struct HeightRounding {
    bool isEnabled = false;
    int multiplier = 1;            // steps per output unit
    std::string units;             // "m" or "ft" when enabled
    std::string unitsSource;       // where the units came from: "/zunits" or the CRS
    std::string disabledReason;    // why rounding is off, when it is

    // The rounded height, or the height itself when rounding is off. The
    // step is found from the height as a float, the same value the
    // unrounded path stores, so both put a height in the same mode bin;
    // a float times 50 or 16 is exact in double precision.
    float Round(double height) const {
        float heightFloat = static_cast<float>(height);
        if (!isEnabled) {
            return heightFloat;
        }
        double stepNumber = std::floor(static_cast<double>(heightFloat) * multiplier);
        return static_cast<float>((stepNumber + 0.5) / multiplier);
    }

    // The step in output units (0.02 m or 1/16 ft)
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
