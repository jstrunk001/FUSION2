#pragma once
#ifndef LP_CRSVALIDATOR_H
#define LP_CRSVALIDATOR_H

// CrsValidator — Category 8 Projection Feasibility Validation
//
// Static methods called from LazuliParameters::prepareForRun() and
// LazuliController::processFullArea().
// Results are written to DiagnosticGeopackage and logged via LazuliLogger.
// None of these methods abort the run (except checkOutputCrs which may abort
// if the output CRS is geographic, since that produces nonsensical results).

namespace lazuli {

class ParameterManager;
class MetadataPdf;

class CrsValidator {
public:
    // QA-report integration: writes LAS-file and DEM-file CRS inventory tables to the
    // metadata PDF, with a practical-equivalence comment per inventory. Files are
    // grouped by CRS via CoordRef::isConsistent. Called from QaHandler::describeInPdf.
    static void describeInPdf(MetadataPdf& pdf, ParameterManager& pm);

    // 8E — Output CRS self-validation (call after parameters are prepared)
    // Returns false if the output CRS is geographic or non-CRS (run should abort).
    // Also performs 8H.2 (EPSG authority sanity check on the projected CRS
    // and its conversion). 8H.1 (the type guard against non-CRS WKT inputs) is
    // implemented inline in AlignmentParameter::prepareForRun() so it fires the
    // first time outputCrs()/metricAlign() is dereferenced.
    static bool checkOutputCrs(ParameterManager& pm);

    // 8A + 8C + 8D — Per-file CRS checks
    // Call AFTER DiagnosticGeopackage::writeLasFiles() has populated _lasFids.
    // 8A: area-of-use check for each file
    // 8C: authority-code consistency across all files
    // 8D: reprojection round-trip error for files needing reprojection
    static void checkLasCrs(ParameterManager& pm);

    // 8B — Neighbor spatial consistency on processing tiles
    // Call AFTER DiagnosticGeopackage::writeProcessingTiles() has populated _tileFids.
    static void checkTileNeighbors(ParameterManager& pm);

    // 8G — Aggregate validation summary (call at end after all other checks)
    static void writeSummary(ParameterManager& pm);

private:
    CrsValidator() = delete;

    // Run-wide counters — reset by checkOutputCrs at start of each run.
    struct RunState {
        int warningCount = 0;
        int errorCount   = 0;
    };
    static RunState& state();
};

} // namespace lazuli
#endif
