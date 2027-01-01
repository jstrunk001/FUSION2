#include "VertUnitsCheck.hpp"
#include "MetadataPdf.hpp"

#include <gdal_priv.h>
#include <cpl_error.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <sstream>

// Pull in ParameterManager and the concrete parameter types we need.
// DiagnosticGeopackage.cpp uses the same pattern.
#include "../parameters/ParameterGetter.hpp"
#include "../parameters/LasFileParameter.hpp"
#include "../parameters/DemParameter.hpp"
#include "LazuliLogger.hpp"

// LazuliGis headers (available via angle-bracket include — see Lazuli.cmake)
#include <LasIO.hpp>
#include <Unit.hpp>

namespace lazuli {

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

bool VertUnitsCheck::_overlaps(double aMin, double aMax, double bMin, double bMax)
{
    return aMin <= bMax && bMin <= aMax;
}

// Map a unit name string to its SI conversion factor (multiply to get metres).
static double unitNameToSI(const std::string& unitName)
{
    using namespace linearUnitPresets;
    if (unitName == meter.name())            return meter.convertOneToSI(1.0);
    if (unitName == internationalFoot.name()) return internationalFoot.convertOneToSI(1.0);
    if (unitName == usSurveyFoot.name())     return usSurveyFoot.convertOneToSI(1.0);
    return 1.0; // unknown — treat as metres to avoid false positives
}

VertUnitsCheck::LasZRange VertUnitsCheck::_combineLasZ(const std::vector<LasZSample>& samples)
{
    LasZRange out{ std::numeric_limits<double>::max(), -std::numeric_limits<double>::max(),
        samples[0].detectedUnit, false };
    const double commonSI = unitNameToSI(out.unit);
    for (const auto& s : samples) {
        const double toCommon = (s.detectedUnit == out.unit) ? 1.0 : unitNameToSI(s.detectedUnit) / commonSI;
        out.zmin = std::min(out.zmin, s.zmin * toCommon);
        out.zmax = std::max(out.zmax, s.zmax * toCommon);
        out.isMixed = out.isMixed || s.detectedUnit != out.unit;
    }
    return out;
}

// ---------------------------------------------------------------------------
// _sampleLasZ
// Opens LasIO (header-only, no point reads) on up to maxN evenly-spaced files.
// ---------------------------------------------------------------------------
std::vector<VertUnitsCheck::LasZSample>
VertUnitsCheck::_sampleLasZ(ParameterManager& pm, int maxN)
{
    std::vector<LasZSample> samples;
    if (pm.isRasterMode()) {
        return samples;
    }

    LasFileParameter& lasParam = pm.getParam<LasFileParameter>();
    const std::vector<std::string>& files = lasParam.lasFileNames();
    const std::vector<Extent>& extents    = pm.lasExtents();

    size_t n = files.size();
    if (n == 0) return samples;

    // Evenly-spaced step so we spread across the tile set
    size_t step = std::max<size_t>(1, n / static_cast<size_t>(maxN));

    for (size_t i = 0; i < n; i += step) {
        if (static_cast<int>(samples.size()) >= maxN) break;
        try {
            LasIO las(files[i]);
            LasZSample s;
            s.file         = files[i];
            s.zmin         = las.header.zmin;
            s.zmax         = las.header.zmax;
            // Unit name comes from the CRS stored in the matching Extent
            s.detectedUnit = (i < extents.size())
                ? extents[i].crs().getZUnits().name()
                : linearUnitPresets::unknownLinear.name();
            samples.push_back(std::move(s));
        }
        catch (...) {
            // Skip unreadable files silently — they will be flagged elsewhere
        }
    }
    return samples;
}

// ---------------------------------------------------------------------------
// _sampleDtmRange
// Opens up to maxN DTM rasters via GDAL and aggregates band-1 statistics.
// Uses approximate stats from embedded metadata when available (fast);
// falls back to a forced scan only when no metadata exists.
// ---------------------------------------------------------------------------
std::optional<std::pair<double, double>>
VertUnitsCheck::_sampleDtmRange(ParameterManager& pm, int maxN)
{
    DemParameter& demParam = pm.getParam<DemParameter>();
    size_t nDem = demParam.nDem();
    if (nDem == 0) return std::nullopt;

    double overallMin =  std::numeric_limits<double>::max();
    double overallMax = -std::numeric_limits<double>::max();
    bool gotAny = false;

    size_t step = std::max<size_t>(1, nDem / static_cast<size_t>(maxN));

    // Suppress GDAL fatal-error handler so a bad raster cannot call abort()
    CPLPushErrorHandler(CPLQuietErrorHandler);

    for (size_t i = 0; i < nDem; i += step) {
        if (static_cast<int>(i / step) >= maxN) break;

        std::string path = demParam.demFilePath(i).string();
        GDALDataset* ds = static_cast<GDALDataset*>(GDALOpen(path.c_str(), GA_ReadOnly));
        if (!ds) continue;

        GDALRasterBand* band = ds->GetRasterBand(1);
        if (band) {
            double bMin, bMax, bMean, bStd;
            // Try fast approximate stats first (uses embedded metadata, no
            // pixel reads). bApproxOK=TRUE, bForce=FALSE.
            CPLErr err = band->GetStatistics(TRUE, FALSE, &bMin, &bMax, &bMean, &bStd);
            if (err != CE_None) {
                // Fall back: bApproxOK=TRUE + bForce=TRUE — GDAL is allowed to
                // subsample (every Nth pixel) instead of scanning every pixel.
                // For tiled VRTs over SMB the bApproxOK=FALSE path was scanning
                // tens of millions of pixels serially and stalling the run for
                // tens of minutes; subsampled stats are accurate enough for the
                // overlap test we use them in.
                err = band->GetStatistics(TRUE, TRUE, &bMin, &bMax, &bMean, &bStd);
            }
            if (err == CE_None && bMax > bMin) {
                overallMin = std::min(overallMin, bMin);
                overallMax = std::max(overallMax, bMax);
                gotAny = true;
            }
        }
        GDALClose(ds);
    }

    CPLPopErrorHandler();

    if (!gotAny) return std::nullopt;
    return std::make_pair(overallMin, overallMax);
}

// ---------------------------------------------------------------------------
// runDiagnostic — full verbose output
// ---------------------------------------------------------------------------
bool VertUnitsCheck::runDiagnostic(ParameterManager& pm)
{
    LazuliLogger& log = LazuliLogger::getLogger();
    log.logMessage("--- Vertical Units Diagnostic ---");

    // --- Sample LAS Z ranges ---
    auto lasSamples = _sampleLasZ(pm, 10);
    if (lasSamples.empty()) {
        log.logMessage("  No LAS files available for Z sampling.");
        return false;
    }

    const LasZRange lasRange = _combineLasZ(lasSamples);
    const double lasMin = lasRange.zmin;
    const double lasMax = lasRange.zmax;
    const std::string detectedUnit = lasRange.unit;

    for (const auto& s : lasSamples) {
        std::ostringstream oss;
        oss << "  LAS sample: " << s.file
            << "  Z=[" << s.zmin << ", " << s.zmax << "]"
            << "  CRS unit: " << s.detectedUnit;
        log.logMessage(oss.str());
    }
    {
        std::ostringstream oss;
        oss << "  Aggregate LAS Z range: [" << lasMin << ", " << lasMax << "]"
            << "  (CRS-detected unit: " << detectedUnit << ")";
        log.logMessage(oss.str());
    }

    if (lasRange.isMixed) {
        log.logMessage("  The LAS files declare different vertical units. Each file is converted by its own unit.");
    }

    // --- Sample DTM elevation range ---
    auto dtmRange = _sampleDtmRange(pm, 3);
    if (!dtmRange) {
        log.logMessage("  No DTM files available or statistics could not be read.");
        log.logMessage("  Cannot perform overlap test.");
        return false;
    }
    double dtmMin = dtmRange->first;
    double dtmMax = dtmRange->second;

    // DTM unit name from first tile's CRS
    std::string dtmUnit = linearUnitPresets::unknownLinear.name();
    DemParameter& demParam = pm.getParam<DemParameter>();
    if (demParam.nDem() > 0) {
        // Bind to named variable so the wrapper outlives the iterator
        auto aligns = demParam.demAligns();
        auto it = aligns.begin();
        dtmUnit = (*it).crs().getZUnits().name();
    }

    {
        std::ostringstream oss;
        oss << "  DTM elevation range (sampled): [" << dtmMin << ", " << dtmMax << "]"
            << "  (CRS-detected unit: " << dtmUnit << ")";
        log.logMessage(oss.str());
    }

    // Convert DTM to SI (metres)
    double dtmSI = unitNameToSI(dtmUnit);
    double dtmMinM = dtmMin * dtmSI;
    double dtmMaxM = dtmMax * dtmSI;

    // --- Overlap tests — one per plausible LAS unit assumption ---
    struct Hypothesis { std::string name; double toSI; };
    const Hypothesis hyps[] = {
        { linearUnitPresets::meter.name(),             linearUnitPresets::meter.convertOneToSI(1.0) },
        { linearUnitPresets::internationalFoot.name(), linearUnitPresets::internationalFoot.convertOneToSI(1.0) },
        { linearUnitPresets::usSurveyFoot.name(),      linearUnitPresets::usSurveyFoot.convertOneToSI(1.0) },
    };

    bool anyOverlap = false;
    for (const auto& h : hyps) {
        double lasMinM = lasMin * h.toSI;
        double lasMaxM = lasMax * h.toSI;
        bool overlaps = _overlaps(lasMinM, lasMaxM, dtmMinM, dtmMaxM);
        std::ostringstream oss;
        oss << "  If LAS Z is in " << h.name
            << ": " << (overlaps ? "OVERLAP with DTM" : "no overlap with DTM");
        if (h.name == detectedUnit) oss << " [CRS-detected]";
        log.logMessage(oss.str());
        if (overlaps) anyOverlap = true;
    }

    if (!anyOverlap) {
        log.logWarning("Vertical units check: LAS Z and DTM elevations do not overlap "
                       "under any unit assumption. Verify both datasets cover the same "
                       "geographic area and that vertical units are correct.");
    }

    log.logMessage("--- End Vertical Units Diagnostic ---");
    return anyOverlap;
}

// ---------------------------------------------------------------------------
// warnIfMismatch — lightweight automatic check, logs only on mismatch
// ---------------------------------------------------------------------------
void VertUnitsCheck::warnIfMismatch(ParameterManager& pm)
{
    if (!pm.demExists()) return;

    auto lasSamples = _sampleLasZ(pm, 10);
    if (lasSamples.empty()) return;

    auto dtmRange = _sampleDtmRange(pm, 2);
    if (!dtmRange) return;

    const LasZRange lasRange = _combineLasZ(lasSamples);
    const double lasMin = lasRange.zmin;
    const double lasMax = lasRange.zmax;
    const std::string detectedUnit = lasRange.unit;

    double dtmMin = dtmRange->first;
    double dtmMax = dtmRange->second;

    // DTM unit
    DemParameter& demParam = pm.getParam<DemParameter>();
    std::string dtmUnit = linearUnitPresets::unknownLinear.name();
    if (demParam.nDem() > 0) {
        // Bind to named variable so the wrapper outlives the iterator
        auto aligns = demParam.demAligns();
        auto it = aligns.begin();
        dtmUnit = (*it).crs().getZUnits().name();
    }

    double dtmMinM = dtmMin * unitNameToSI(dtmUnit);
    double dtmMaxM = dtmMax * unitNameToSI(dtmUnit);

    // Check if CRS-detected unit produces overlap
    bool detectedOverlaps = _overlaps(
        lasMin * unitNameToSI(detectedUnit),
        lasMax * unitNameToSI(detectedUnit),
        dtmMinM, dtmMaxM);

    if (detectedOverlaps) return; // No mismatch to warn about

    // Find an alternative that does overlap
    struct Hypothesis { std::string name; double toSI; };
    const Hypothesis hyps[] = {
        { linearUnitPresets::meter.name(),             linearUnitPresets::meter.convertOneToSI(1.0) },
        { linearUnitPresets::internationalFoot.name(), linearUnitPresets::internationalFoot.convertOneToSI(1.0) },
        { linearUnitPresets::usSurveyFoot.name(),      linearUnitPresets::usSurveyFoot.convertOneToSI(1.0) },
    };

    std::string alternativeUnit;
    for (const auto& h : hyps) {
        if (h.name == detectedUnit) continue;
        if (_overlaps(lasMin * h.toSI, lasMax * h.toSI, dtmMinM, dtmMaxM)) {
            alternativeUnit = h.name;
            break;
        }
    }

    LazuliLogger& log = LazuliLogger::getLogger();
    std::ostringstream oss;
    oss << "Vertical units warning: LAS Z range [" << lasMin << ", " << lasMax << "] "
        << "detected as " << detectedUnit
        << " does not overlap DTM elevation range [" << dtmMin << ", " << dtmMax << "] "
        << "(" << dtmUnit << ").";
    if (!alternativeUnit.empty()) {
        // Compute suggested k: converts from alternativeUnit to the output horizontal unit
        // k = SI_per_alternativeUnit / SI_per_outputUnit
        using namespace linearUnitPresets;
        double altSI  = unitNameToSI(alternativeUnit);
        double outSI  = unitNameToSI(pm.outUnits().name());
        if (outSI > 0.0) {
            double suggestedK = altSI / outSI;
            oss << " Treating LAS as " << alternativeUnit << " would produce overlap."
                << " Suggested vert-unit=" << alternativeUnit
                << " (scale factor k=" << suggestedK << ").";
        } else {
            oss << " Treating LAS as " << alternativeUnit << " would produce overlap. "
                << "Consider specifying vertical units manually.";
        }
    }
    else {
        oss << " No standard unit assumption produces overlap. "
            << "Verify that LAS and DTM cover the same area and check vertical units.";
    }
    log.logWarning(oss.str());
}

// ---------------------------------------------------------------------------
// describeInPdf — QA-report integration
// ---------------------------------------------------------------------------
void VertUnitsCheck::describeInPdf(MetadataPdf& pdf, ParameterManager& pm)
{
    pdf.writeSubsectionTitle("Vertical Units Diagnostic");

    if (!pm.demExists()) {
        pdf.writeTextBlockWithWrap(
            "No DEM was configured for this run, so a vertical-units overlap check between "
            "LAS Z and DEM Z is not applicable.");
        pdf.blankLine();
        return;
    }

    // Sample LAS Z headers and DEM band statistics (same approach as warnIfMismatch).
    auto lasSamples = _sampleLasZ(pm, 10);
    auto dtmRange = _sampleDtmRange(pm, 2);

    if (lasSamples.empty() || !dtmRange) {
        pdf.writeTextBlockWithWrap(
            "Could not sample LAS Z headers and/or DEM band statistics. The full vertical-"
            "units diagnostic was not completed. See processingLog.txt for any errors.");
        pdf.blankLine();
        return;
    }

    // Aggregate LAS Z range and detected unit.
    const LasZRange lasRange = _combineLasZ(lasSamples);
    const double lasMin = lasRange.zmin;
    const double lasMax = lasRange.zmax;
    const std::string detectedUnit = lasRange.unit;

    const double dtmMin = dtmRange->first;
    const double dtmMax = dtmRange->second;

    // DEM Z unit (best-effort — same logic as warnIfMismatch).
    std::string dtmUnit = linearUnitPresets::unknownLinear.name();
    DemParameter& demParam = pm.getParam<DemParameter>();
    if (demParam.nDem() > 0) {
        auto aligns = demParam.demAligns();
        auto it = aligns.begin();
        dtmUnit = (*it).crs().getZUnits().name();
    }

    const std::string outXyUnit = pm.outUnits().isUnknown() ? std::string("unknown") : pm.outUnits().name();

    // Summary line.
    {
        std::ostringstream oss;
        oss << "Sampled LAS Z range: [" << lasMin << ", " << lasMax << "] declared " << detectedUnit
            << " (from " << lasSamples.size() << " LAS file headers). "
            << "Sampled DEM Z range: [" << dtmMin << ", " << dtmMax << "] declared " << dtmUnit << ". "
            << "Output XY unit: " << outXyUnit << ".";
        pdf.writeTextBlockWithWrap(oss.str());
        pdf.blankLine();
    }

    // Overlap-by-hypothesis table — does the LAS Z range overlap the DEM range
    // under each plausible unit interpretation for LAS?
    using namespace linearUnitPresets;
    struct Hypothesis { std::string name; double toSI; };
    const Hypothesis hyps[] = {
        { meter.name(),             meter.convertOneToSI(1.0) },
        { internationalFoot.name(), internationalFoot.convertOneToSI(1.0) },
        { usSurveyFoot.name(),      usSurveyFoot.convertOneToSI(1.0) },
    };

    const double dtmMinM = dtmMin * unitNameToSI(dtmUnit);
    const double dtmMaxM = dtmMax * unitNameToSI(dtmUnit);

    auto fmt = [](double v) { std::ostringstream o; o.precision(1); o << std::fixed << v; return o.str(); };
    bool detectedOverlaps = false;
    pdf.writeTextBlockWithWrap(
        "Overlap test: if LAS Z were interpreted as each unit below, would its range overlap "
        "the DEM elevation range? The line marked * is the unit Lazuli detected from the LAS "
        "CRS header. A line with overlap=NO under the detected unit indicates a unit mismatch. "
        "DEM range in metres: " + fmt(dtmMinM) + " to " + fmt(dtmMaxM) + ".");
    for (const auto& h : hyps) {
        const double aMin = lasMin * h.toSI;
        const double aMax = lasMax * h.toSI;
        const bool ok = _overlaps(aMin, aMax, dtmMinM, dtmMaxM);
        const bool isDetected = (h.name == detectedUnit);
        if (isDetected) detectedOverlaps = ok;
        std::ostringstream line;
        line << (isDetected ? "* " : "  ") << "If LAS Z is in " << h.name
             << ": LAS in metres = [" << fmt(aMin) << ", " << fmt(aMax) << "]"
             << " — overlap with DEM: " << (ok ? "yes" : "NO");
        pdf.writeTextBlockWithWrap(line.str());
    }
    pdf.blankLine();

    // Verdict.
    std::ostringstream verdict;
    if (detectedOverlaps) {
        verdict << "Verdict: LAS Z (declared " << detectedUnit << ") and DEM Z (declared " << dtmUnit
                << ") overlap under their declared units — no vertical-units issue detected.";
    } else {
        // Recommend the first hypothesis that overlaps.
        std::string suggested;
        for (const auto& h : hyps) {
            if (h.name == detectedUnit) continue;
            const double aMin = lasMin * h.toSI;
            const double aMax = lasMax * h.toSI;
            if (_overlaps(aMin, aMax, dtmMinM, dtmMaxM)) { suggested = h.name; break; }
        }
        if (!suggested.empty()) {
            verdict << "Verdict: LAS Z under the declared unit (" << detectedUnit
                    << ") does NOT overlap DEM Z; treating LAS as " << suggested
                    << " would produce overlap. Set vert-unit=" << suggested
                    << " on the Processing Options tab (or pass --vert-unit on the CLI).";
        } else {
            verdict << "Verdict: LAS Z does not overlap DEM Z under any standard unit assumption. "
                       "Verify that LAS and DEM cover the same geographic area and that the DEM "
                       "elevation range is plausible.";
        }
    }
    pdf.writeTextBlockWithWrap(verdict.str());
    pdf.blankLine();
}

} // namespace lazuli
