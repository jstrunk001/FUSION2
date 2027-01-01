#pragma once
#ifndef LP_VERTUNITSCHECK_H
#define LP_VERTUNITSCHECK_H

#include <string>
#include <vector>
#include <optional>
#include <utility>

namespace lazuli {

class ParameterManager;
class MetadataPdf;

// Diagnostic tool for detecting vertical unit mismatches between LAS and DTM files.
//
// Samples a subset of LAS headers (fast, no point reads) to get the declared Z range,
// samples DTM raster band statistics via GDAL, then tests whether the LAS Z values
// overlap the DTM elevation range under each plausible unit assumption (meters,
// international feet, US survey feet).  Results are written to the run log.
class VertUnitsCheck {
public:
    // Full diagnostic: logs per-file Z ranges, DTM range, and overlap test results.
    // Returns true if at least one unit assumption produces overlap.
    static bool runDiagnostic(ParameterManager& pm);

    // Lightweight automatic warning: runs the same checks but only logs a warning
    // when the CRS-detected units do NOT produce overlap and another unit does.
    static void warnIfMismatch(ParameterManager& pm);

    // QA-report integration: writes a Vertical Units Diagnostic section to the
    // metadata PDF. Summarises declared Z units across LAS / DEM CRSes vs the
    // run's output Z unit, plus a sampled LAS Z-range / DEM Z-range comparison
    // under each plausible unit assumption (mirrors warnIfMismatch's logic).
    // Called from QaHandler::describeInPdf.
    static void describeInPdf(MetadataPdf& pdf, ParameterManager& pm);

private:
    struct LasZSample {
        std::string file;
        double zmin;
        double zmax;
        std::string detectedUnit; // human-readable unit name from CRS
    };

    // The Z range of all samples together. Each file is first converted by its own
    // declared unit into the unit of the first sample, so a folder that mixes feet
    // and meters gives one meaningful range.
    struct LasZRange {
        double zmin;
        double zmax;
        std::string unit;
        bool isMixed; // the files declare different vertical units
    };
    static LasZRange _combineLasZ(const std::vector<LasZSample>& samples);

    static std::vector<LasZSample> _sampleLasZ(ParameterManager& pm, int maxN);
    static std::optional<std::pair<double, double>> _sampleDtmRange(ParameterManager& pm, int maxN);
    static bool _overlaps(double aMin, double aMax, double bMin, double bMax);
};

} // namespace lazuli

#endif
