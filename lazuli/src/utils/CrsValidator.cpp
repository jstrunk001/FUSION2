// CrsValidator.cpp — Category 8: Projection Feasibility Validation
// Implements 8E, 8A, 8C, 8D, 8B, 8G checks called from LazuliParameters::prepareForRun()
// and LazuliController::processFullArea().

#include "CrsValidator.hpp"
#include "DiagnosticGeopackage.hpp"
#include "LazuliLogger.hpp"
#include "MetadataPdf.hpp"

// Lazuli parameter interface (brings in param_pch → LazuliGis → proj.h, gdal, CoordRef, etc.)
#include "../parameters/ParameterGetter.hpp"
#include "../parameters/DemParameter.hpp"

// Lazuli GIS types explicitly needed
#include <CoordRef.hpp>
#include <Raster.hpp>

#include <cmath>
#include <sstream>
#include <set>
#include <algorithm>
#include <limits>
#include <numeric>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

namespace lazuli {

// ─── Run state ─────────────────────────────────────────────────────────────

CrsValidator::RunState& CrsValidator::state()
{
    static RunState s;
    return s;
}

// ─── Internal helpers ───────────────────────────────────────────────────────

namespace {

constexpr double deg2rad(double d) { return d * M_PI / 180.0; }

// Haversine great-circle distance between two lon/lat points (degrees), result in metres
double haversineMetres(double lon1, double lat1, double lon2, double lat2)
{
    constexpr double R = 6371000.0;
    double dLat = deg2rad(lat2 - lat1);
    double dLon = deg2rad(lon2 - lon1);
    double a = std::sin(dLat / 2) * std::sin(dLat / 2)
             + std::cos(deg2rad(lat1)) * std::cos(deg2rad(lat2))
             * std::sin(dLon / 2) * std::sin(dLon / 2);
    return R * 2.0 * std::atan2(std::sqrt(a), std::sqrt(1 - a));
}

// Project a single XY point using a PROJ transform (already normalised for visualisation).
// Returns {lon, lat} in degrees, or {NaN, NaN} on failure.
std::pair<double, double> projectPoint(PJ_CONTEXT* ctx, PJ* transform,
                                        double x, double y)
{
    (void)ctx; // unused after normalize; PROJ 9.x uses thread-local context
    PJ_COORD in  = proj_coord(x, y, 0.0, 0.0);
    PJ_COORD out = proj_trans(transform, PJ_FWD, in);
    if (out.lp.lam == HUGE_VAL || out.lp.phi == HUGE_VAL) {
        return { std::numeric_limits<double>::quiet_NaN(),
                 std::numeric_limits<double>::quiet_NaN() };
    }
    return { out.lp.lam, out.lp.phi }; // lon, lat degrees
}

// Round-trip: native CRS → output CRS → native CRS, return distance in metres.
// Returns NaN on failure.
double roundTripErrorMetres(PJ_CONTEXT* ctx,
                             double cx, double cy,
                             const CoordRef& nativeCrs,
                             const CoordRef& outputCrs)
{
    if (nativeCrs.isEmpty() || outputCrs.isEmpty())
        return std::numeric_limits<double>::quiet_NaN();

    std::string nativeWkt = nativeCrs.getCompleteWKT();
    std::string outputWkt = outputCrs.getCompleteWKT();

    PJ* fwd = proj_create_crs_to_crs(ctx, nativeWkt.c_str(), outputWkt.c_str(), nullptr);
    if (!fwd) return std::numeric_limits<double>::quiet_NaN();
    PJ* fwdN = proj_normalize_for_visualization(ctx, fwd);
    proj_destroy(fwd);
    if (!fwdN) return std::numeric_limits<double>::quiet_NaN();

    PJ* bwd = proj_create_crs_to_crs(ctx, outputWkt.c_str(), nativeWkt.c_str(), nullptr);
    if (!bwd) { proj_destroy(fwdN); return std::numeric_limits<double>::quiet_NaN(); }
    PJ* bwdN = proj_normalize_for_visualization(ctx, bwd);
    proj_destroy(bwd);
    if (!bwdN) { proj_destroy(fwdN); return std::numeric_limits<double>::quiet_NaN(); }

    PJ_COORD in1  = proj_coord(cx, cy, 0.0, 0.0);
    PJ_COORD mid  = proj_trans(fwdN, PJ_FWD, in1);
    PJ_COORD back = proj_trans(bwdN, PJ_FWD, mid);

    proj_destroy(fwdN);
    proj_destroy(bwdN);

    if (back.xy.x == HUGE_VAL || back.xy.y == HUGE_VAL)
        return std::numeric_limits<double>::quiet_NaN();

    // Convert distance to metres using native CRS xy units
    auto xyUnits = nativeCrs.getXYLinearUnits();
    double convToMetres = xyUnits.has_value()
        ? xyUnits->convertOneFromThis(1.0, linearUnitPresets::meter)
        : 1.0;

    double dx = back.xy.x - cx;
    double dy = back.xy.y - cy;
    return std::sqrt(dx * dx + dy * dy) * convToMetres;
}

// ── CAT-8H — PJ_TYPE classification helpers ─────────────────────────────────
//
// PROJ can parse a WKT fragment that is *not* a CRS (e.g. a bare
// CONVERSION[...] block, a TRANSFORMATION, or a datum). These objects then
// fail or misbehave inside Lazuli because the rest of the code assumes a CRS.
// pjTypeIsCrs() lets us reject non-CRS inputs early with a specific message.
bool pjTypeIsCrs(PJ_TYPE t)
{
    switch (t) {
    case PJ_TYPE_CRS:
    case PJ_TYPE_GEODETIC_CRS:
    case PJ_TYPE_GEOCENTRIC_CRS:
    case PJ_TYPE_GEOGRAPHIC_CRS:
    case PJ_TYPE_GEOGRAPHIC_2D_CRS:
    case PJ_TYPE_GEOGRAPHIC_3D_CRS:
    case PJ_TYPE_VERTICAL_CRS:
    case PJ_TYPE_PROJECTED_CRS:
    case PJ_TYPE_COMPOUND_CRS:
    case PJ_TYPE_TEMPORAL_CRS:
    case PJ_TYPE_ENGINEERING_CRS:
    case PJ_TYPE_BOUND_CRS:
    case PJ_TYPE_OTHER_CRS:
        return true;
    default:
        return false;
    }
}

const char* pjTypeName(PJ_TYPE t)
{
    switch (t) {
    case PJ_TYPE_UNKNOWN:                 return "Unknown";
    case PJ_TYPE_ELLIPSOID:               return "Ellipsoid";
    case PJ_TYPE_PRIME_MERIDIAN:          return "PrimeMeridian";
    case PJ_TYPE_GEODETIC_REFERENCE_FRAME:return "GeodeticReferenceFrame";
    case PJ_TYPE_VERTICAL_REFERENCE_FRAME:return "VerticalReferenceFrame";
    case PJ_TYPE_DATUM_ENSEMBLE:          return "DatumEnsemble";
    case PJ_TYPE_CRS:                     return "CRS";
    case PJ_TYPE_GEODETIC_CRS:            return "GeodeticCRS";
    case PJ_TYPE_GEOCENTRIC_CRS:          return "GeocentricCRS";
    case PJ_TYPE_GEOGRAPHIC_CRS:          return "GeographicCRS";
    case PJ_TYPE_GEOGRAPHIC_2D_CRS:       return "Geographic2DCRS";
    case PJ_TYPE_GEOGRAPHIC_3D_CRS:       return "Geographic3DCRS";
    case PJ_TYPE_VERTICAL_CRS:            return "VerticalCRS";
    case PJ_TYPE_PROJECTED_CRS:           return "ProjectedCRS";
    case PJ_TYPE_COMPOUND_CRS:            return "CompoundCRS";
    case PJ_TYPE_TEMPORAL_CRS:            return "TemporalCRS";
    case PJ_TYPE_ENGINEERING_CRS:         return "EngineeringCRS";
    case PJ_TYPE_BOUND_CRS:               return "BoundCRS";
    case PJ_TYPE_OTHER_CRS:               return "OtherCRS";
    case PJ_TYPE_CONVERSION:              return "Conversion";
    case PJ_TYPE_TRANSFORMATION:          return "Transformation";
    case PJ_TYPE_CONCATENATED_OPERATION:  return "ConcatenatedOperation";
    case PJ_TYPE_OTHER_COORDINATE_OPERATION: return "OtherCoordinateOperation";
    default:                              return "Other";
    }
}

} // anonymous namespace

// ─── 8E — Output CRS self-validation ────────────────────────────────────────

bool CrsValidator::checkOutputCrs(ParameterManager& pm)
{
    // Reset run-wide counters
    state() = RunState{};

    LazuliLogger& log = LazuliLogger::getLogger();
    DiagnosticGeopackage& gpkg = DiagnosticGeopackage::get();

    const CoordRef& outCrs = pm.outputCrs();
    PJ_CONTEXT* ctx = ProjContextByThread::get();

    // ── Belt-and-braces type guard (8H.1 already ran before the parameter
    // loop, but pm.outputCrs() is alignment-derived and may differ from
    // userCrsSpecification(), so re-check here for safety). ────────────
    if (outCrs.isEmpty()) {
        std::string note = "Output CRS is empty. Provide a projected CRS "
            "(EPSG code, .prj file, or full PROJCRS[...] WKT).";
        log.logError(note);
        gpkg.addOutputCrsConfigRow("output_crs_type",               "Empty");
        gpkg.addOutputCrsConfigRow("output_crs_feasibility",        "error");
        gpkg.addOutputCrsConfigRow("output_crs_feasibility_notes",  note);
        gpkg.addOutputCrsConfigRow("output_crs_is_projected",       "no");
        gpkg.addOutputCrsConfigRow("output_crs_aou_overlaps_data",  "unknown");
        state().errorCount++;
        return false;
    }

    PJ_TYPE outType = proj_get_type(outCrs.getPtr());
    gpkg.addOutputCrsConfigRow("output_crs_type", pjTypeName(outType));

    if (!pjTypeIsCrs(outType)) {
        std::string note = "Output CRS resolved to a "
            + std::string(pjTypeName(outType))
            + " (not a CRS). This should have been caught by checkOutputCrsType "
              "earlier in prepareForRun.";
        log.logError("Cat8H: " + note);
        gpkg.addOutputCrsConfigRow("output_crs_feasibility",        "error");
        gpkg.addOutputCrsConfigRow("output_crs_feasibility_notes",  note);
        gpkg.addOutputCrsConfigRow("output_crs_is_projected",       "no");
        gpkg.addOutputCrsConfigRow("output_crs_aou_overlaps_data",  "unknown");
        state().errorCount++;
        return false;
    }

    // ── 1. Is it projected? ──────────────────────────────────────────────
    bool isProj = outCrs.isProjected();
    gpkg.addOutputCrsConfigRow("output_crs_is_projected", isProj ? "yes" : "no");

    if (!isProj) {
        std::string note = "Output CRS '" + outCrs.getShortName()
            + "' is geographic (not projected). Lazuli requires a projected CRS "
              "(e.g. UTM, State Plane). Set the output CRS to a projected system.";
        log.logError(note);
        gpkg.addOutputCrsConfigRow("output_crs_feasibility",       "error");
        gpkg.addOutputCrsConfigRow("output_crs_feasibility_notes", note);
        gpkg.addOutputCrsConfigRow("output_crs_aou_overlaps_data", "unknown");
        state().errorCount++;
        return false; // caller should sendAbortSignal
    }

    // CAT-8H.2 (EPSG authority sanity check) runs in
    // AlignmentParameter::prepareForRun before withAlteredLinearUnits() strips
    // the original ID[...] stamps from the user's WKT.

    // ── 2. Area of use ───────────────────────────────────────────────────
    const PJ*   pj  = outCrs.getPtr();

    double wLon = 0.0, sLat = 0.0, eLon = 0.0, nLat = 0.0;
    bool hasAoU = false;

    if (pj) {
        const char* aouName = nullptr;
        hasAoU = (proj_get_area_of_use(ctx, pj, &wLon, &sLat, &eLon, &nLat, &aouName) != 0);
    }

    // ── 3. Check linear units match output units ─────────────────────────
    auto xyUnits = outCrs.getXYLinearUnits();
    bool unitsOk = true;
    if (xyUnits.has_value() && !pm.outUnits().isUnknown()) {
        unitsOk = pm.outUnits().isConsistent(*xyUnits);
        if (!unitsOk) {
            std::string unitWarning =
                "OUTPUT CRS IS " + xyUnits->name()
                + " BUT OUTPUT UNITS ARE SET TO " + pm.outUnits().name()
                + ". Results will be in CRS units, not the selected output units. "
                  "Change the Output CRS to a " + pm.outUnits().name() + " projection.";
            log.logWarning("Cat8E: " + unitWarning);
            log.setAlertBanner(unitWarning);
            state().warningCount++;
        }
    }

    // ── 4. Does the AoU overlap with the data bounding box? ─────────────
    bool aouOverlaps = true;
    std::string aouOverlapStr = "unknown";

    if (hasAoU) {
        const auto& extents = pm.lasExtents();
        if (!extents.empty()) {
            double dataWLon =  180.0, dataELon = -180.0;
            double dataSLat =   90.0, dataNLat =  -90.0;

            const char* wgs84Str = "EPSG:4326";
            for (const Extent& e : extents) {
                if (e.crs().isEmpty()) continue;
                std::string nativeCrsStr = e.crs().getCompleteWKT();
                PJ* xf = proj_create_crs_to_crs(ctx, nativeCrsStr.c_str(), wgs84Str, nullptr);
                if (!xf) continue;
                PJ* xfN = proj_normalize_for_visualization(ctx, xf);
                proj_destroy(xf);
                if (!xfN) continue;

                double xs[4] = { e.xmin(), e.xmax(), e.xmin(), e.xmax() };
                double ys[4] = { e.ymin(), e.ymin(), e.ymax(), e.ymax() };
                for (int k = 0; k < 4; ++k) {
                    auto [lon, lat] = projectPoint(ctx, xfN, xs[k], ys[k]);
                    if (std::isnan(lon) || std::isnan(lat)) continue;
                    dataWLon = std::min(dataWLon, lon);
                    dataELon = std::max(dataELon, lon);
                    dataSLat = std::min(dataSLat, lat);
                    dataNLat = std::max(dataNLat, lat);
                }
                proj_destroy(xfN);
            }

            if (dataWLon <= dataELon && dataSLat <= dataNLat) {
                bool noOverlap = dataWLon > eLon || dataELon < wLon
                              || dataSLat > nLat || dataNLat < sLat;
                aouOverlaps   = !noOverlap;
                aouOverlapStr = aouOverlaps ? "yes" : "no";

                if (!aouOverlaps) {
                    std::ostringstream oss;
                    oss << "Output CRS area of use [" << wLon << "W, " << eLon
                        << "E, " << sLat << "S, " << nLat << "N] "
                        << "does not overlap the data extent [" << dataWLon
                        << "W, " << dataELon << "E, " << dataSLat
                        << "S, " << dataNLat << "N].";
                    log.logWarning("Cat8E: " + oss.str());
                    state().warningCount++;
                }
            }
        }
    }

    gpkg.addOutputCrsConfigRow("output_crs_aou_overlaps_data", aouOverlapStr);

    // ── 5. Overall feasibility ───────────────────────────────────────────
    std::string feasibility = "ok";
    std::string notes;
    if (!aouOverlaps) {
        feasibility = "warning";
        notes = "Output CRS area of use may not cover your data extent.";
    }
    if (!unitsOk) {
        feasibility = "warning";
        notes += (notes.empty() ? "" : " ")
            + std::string("Output CRS linear units differ from requested output units.");
    }

    gpkg.addOutputCrsConfigRow("output_crs_feasibility",       feasibility);
    gpkg.addOutputCrsConfigRow("output_crs_feasibility_notes", notes.empty() ? "ok" : notes);

    return true;
}

// ─── 8A + 8C + 8D ───────────────────────────────────────────────────────────

void CrsValidator::checkLasCrs(ParameterManager& pm)
{
    LazuliLogger& log = LazuliLogger::getLogger();
    DiagnosticGeopackage& gpkg = DiagnosticGeopackage::get();

    PJ_CONTEXT* ctx = ProjContextByThread::get();
    const char* wgs84Str = "EPSG:4326";
    const CoordRef& outputCrs = pm.outputCrs();

    const auto& extents = pm.lasExtents();
    std::set<std::string> uniqueCrsCodes;
    int nocrsCnt = 0;

    // Wrap all 8857 updateLasCrsValidation() calls in a single SQLite
    // transaction — over SMB this is the difference between hours (per-row
    // commit + fsync round-trip) and seconds. Guard commits on scope exit
    // so the consistency summary block below runs in its own commit.
    DiagnosticGeopackage::TransactionGuard txn{ gpkg };
    for (size_t i = 0; i < extents.size(); ++i) {
        const Extent& e = extents[i];
        const CoordRef& crs = e.crs();

        // ── 8A: area-of-use check ──────────────────────────────────────
        double aouW = std::numeric_limits<double>::quiet_NaN();
        double aouS = std::numeric_limits<double>::quiet_NaN();
        double aouE = std::numeric_limits<double>::quiet_NaN();
        double aouN = std::numeric_limits<double>::quiet_NaN();
        double centLon = std::numeric_limits<double>::quiet_NaN();
        double centLat = std::numeric_limits<double>::quiet_NaN();
        int    insideAou = 0;
        double aouDistDeg = 0.0;
        std::string crsFeasibility = "ok";
        std::string crsFeasibilityNotes;

        if (crs.isEmpty()) {
            ++nocrsCnt;
            crsFeasibility = "error";
            crsFeasibilityNotes = "No CRS defined in file header.";
        } else {
            // Get area of use for this file's CRS.
            // LAS files often carry a compound (3D) CRS that includes Z units;
            // proj_get_area_of_use() may fail on compound CRSes.
            // Try the full CRS first, then fall back to just the horizontal component.
            double w = 0.0, s = 0.0, en = 0.0, n = 0.0;
            const char* aouName = nullptr;
            bool hasAoU = (proj_get_area_of_use(ctx, crs.getPtr(), &w, &s, &en, &n, &aouName) != 0);
            if (!hasAoU) {
                // Try extracting the horizontal (geodetic) sub-CRS
                PJ* horizCrs = proj_crs_get_horizontal_datum(ctx, crs.getPtr());
                if (!horizCrs) horizCrs = proj_get_source_crs(ctx, crs.getPtr());
                if (horizCrs) {
                    hasAoU = (proj_get_area_of_use(ctx, horizCrs, &w, &s, &en, &n, &aouName) != 0);
                    proj_destroy(horizCrs);
                }
            }
            if (hasAoU) { aouW = w; aouS = s; aouE = en; aouN = n; }
            else {
                log.logVerbose("[verbose] Cat8A[" + std::to_string(i)
                    + "]: proj_get_area_of_use returned no result for CRS: "
                    + crs.getEPSG());
            }

            // Project centroid to WGS84
            double cx = (e.xmin() + e.xmax()) / 2.0;
            double cy = (e.ymin() + e.ymax()) / 2.0;

            std::string nativeCrsStr = crs.getCompleteWKT();
            PJ* xf = proj_create_crs_to_crs(ctx, nativeCrsStr.c_str(), wgs84Str, nullptr);
            if (xf) {
                PJ* xfN = proj_normalize_for_visualization(ctx, xf);
                proj_destroy(xf);
                if (xfN) {
                    auto [lon, lat] = projectPoint(ctx, xfN, cx, cy);
                    centLon = lon;
                    centLat = lat;
                    proj_destroy(xfN);
                }
            }

            if (hasAoU && !std::isnan(centLon) && !std::isnan(centLat)) {
                bool inside = centLon >= aouW && centLon <= aouE
                           && centLat >= aouS && centLat <= aouN;
                insideAou = inside ? 1 : 0;

                if (!inside) {
                    double dLon = std::max(0.0, std::max(aouW - centLon, centLon - aouE));
                    double dLat = std::max(0.0, std::max(aouS - centLat, centLat - aouN));
                    aouDistDeg = std::sqrt(dLon * dLon + dLat * dLat);

                    std::ostringstream oss;
                    oss << "File centroid (" << centLon << ", " << centLat
                        << ") is " << aouDistDeg
                        << " deg outside the CRS area of use.";

                    if (aouDistDeg > 10.0) {
                        crsFeasibility = "error";
                        oss << " CRS may be wrong.";
                        crsFeasibilityNotes = oss.str();
                        log.logWarning("Cat8A[" + std::to_string(i) + "]: " + crsFeasibilityNotes);
                        state().errorCount++;
                    } else if (aouDistDeg > 2.0) {
                        crsFeasibility = "warning";
                        crsFeasibilityNotes = oss.str();
                        log.logWarning("Cat8A[" + std::to_string(i) + "]: " + crsFeasibilityNotes);
                        state().warningCount++;
                    }
                }
            }

            // ── 8C: collect authority codes ────────────────────────────
            uniqueCrsCodes.insert(crs.getEPSG());
        }

        // ── 8D: round-trip error ───────────────────────────────────────
        double rtError = std::numeric_limits<double>::quiet_NaN();
        std::string rtStatus = "ok";

        if (!crs.isEmpty() && !outputCrs.isEmpty() && !crs.isSame(outputCrs)) {
            double cx = (e.xmin() + e.xmax()) / 2.0;
            double cy = (e.ymin() + e.ymax()) / 2.0;
            rtError = roundTripErrorMetres(ctx, cx, cy, crs, outputCrs);

            if (!std::isnan(rtError)) {
                if (rtError > 100.0) {
                    rtStatus = "error";
                    std::ostringstream oss;
                    oss << "Round-trip reprojection error = " << rtError
                        << " m. CRS may be incompatible.";
                    log.logWarning("Cat8D[" + std::to_string(i) + "]: " + oss.str());
                    state().errorCount++;
                } else if (rtError > 1.0) {
                    rtStatus = "warning";
                    log.logWarning("Cat8D[" + std::to_string(i)
                        + "]: round-trip error = " + std::to_string(rtError) + " m");
                    state().warningCount++;
                } else if (rtError > 0.01) {
                    rtStatus = "note";
                    log.logVerbose("[verbose] Cat8D[" + std::to_string(i)
                        + "]: round-trip error = " + std::to_string(rtError) + " m");
                }
            }
        }

        // Write 8A + 8D columns for this LAS file
        gpkg.updateLasCrsValidation(i,
            aouW, aouE, aouS, aouN,
            centLon, centLat,
            insideAou,
            aouDistDeg,
            crsFeasibility, crsFeasibilityNotes,
            rtError, rtStatus);
    }

    // ── 8C: consistency summary ────────────────────────────────────────────
    std::ostringstream codeList;
    bool first = true;
    for (const auto& code : uniqueCrsCodes) {
        if (!first) codeList << ",";
        codeList << code;
        first = false;
    }
    gpkg.addOutputCrsConfigRow("las_crs_codes", codeList.str());

    std::string crsConsistent = "yes";
    if (nocrsCnt > 0 && extents.size() > 0 && nocrsCnt == static_cast<int>(extents.size())) {
        crsConsistent = "error";
        log.logWarning("Cat8C: No CRS defined in any LAS file.");
        state().errorCount++;
    } else if (nocrsCnt > 0) {
        crsConsistent = "warning";
        log.logWarning("Cat8C: " + std::to_string(nocrsCnt) + " LAS file(s) have no CRS defined.");
        state().warningCount++;
    } else if (uniqueCrsCodes.size() > 1) {
        crsConsistent = "warning";
        log.logWarning("Cat8C: LAS files have " + std::to_string(uniqueCrsCodes.size())
            + " different CRS codes: " + codeList.str());
        state().warningCount++;
    }
    gpkg.addOutputCrsConfigRow("las_crs_consistent", crsConsistent);
}

// ─── 8B — Neighbor spatial consistency ─────────────────────────────────────

void CrsValidator::checkTileNeighbors(ParameterManager& pm)
{
    LazuliLogger& log = LazuliLogger::getLogger();
    DiagnosticGeopackage& gpkg = DiagnosticGeopackage::get();

    auto layout = pm.layout();
    if (!layout) return;

    PJ_CONTEXT* ctx = ProjContextByThread::get();
    const CoordRef& outputCrs = pm.outputCrs();
    if (outputCrs.isEmpty()) return;

    const char* wgs84Str = "EPSG:4326";
    std::string outputCrsStr = outputCrs.getCompleteWKT();

    PJ* xf = proj_create_crs_to_crs(ctx, outputCrsStr.c_str(), wgs84Str, nullptr);
    if (!xf) return;
    PJ* xfN = proj_normalize_for_visualization(ctx, xf);
    proj_destroy(xf);
    if (!xfN) return;

    rowcol_t nrow = layout->nrow();
    rowcol_t ncol = layout->ncol();
    cell_t   nc   = layout->ncell();

    // Project centroids of all tiles to WGS84
    struct TilePt { double lon, lat; bool valid; };
    std::vector<TilePt> pts(static_cast<size_t>(nc));

    for (cell_t cell = 0; cell < nc; ++cell) {
        double cx = layout->xFromCell(cell);
        double cy = layout->yFromCell(cell);
        auto [lon, lat] = projectPoint(ctx, xfN, cx, cy);
        pts[static_cast<size_t>(cell)] = { lon, lat, !std::isnan(lon) };
    }

    // Collect inter-neighbor distances to compute median
    std::vector<double> allDists;
    allDists.reserve(static_cast<size_t>(nc) * 2);

    for (cell_t cell = 0; cell < nc; ++cell) {
        if (!pts[static_cast<size_t>(cell)].valid) continue;
        rowcol_t row = layout->rowFromCell(cell);
        rowcol_t col = layout->colFromCell(cell);

        if (col + 1 < ncol) {
            cell_t nb = layout->cellFromRowCol(row, col + 1);
            if (pts[static_cast<size_t>(nb)].valid) {
                allDists.push_back(haversineMetres(
                    pts[static_cast<size_t>(cell)].lon, pts[static_cast<size_t>(cell)].lat,
                    pts[static_cast<size_t>(nb)].lon,   pts[static_cast<size_t>(nb)].lat));
            }
        }
        if (row + 1 < nrow) {
            cell_t nb = layout->cellFromRowCol(row + 1, col);
            if (pts[static_cast<size_t>(nb)].valid) {
                allDists.push_back(haversineMetres(
                    pts[static_cast<size_t>(cell)].lon, pts[static_cast<size_t>(cell)].lat,
                    pts[static_cast<size_t>(nb)].lon,   pts[static_cast<size_t>(nb)].lat));
            }
        }
    }

    double medianDist = 0.0;
    if (!allDists.empty()) {
        std::sort(allDists.begin(), allDists.end());
        medianDist = allDists[allDists.size() / 2];
    }

    // Per-tile checks — wrap GPKG updates in a single SQLite transaction so
    // each updateTileProjValidation isn't its own SMB commit/fsync.
    DiagnosticGeopackage::TransactionGuard txn{ gpkg };
    for (cell_t cell = 0; cell < nc; ++cell) {
        const TilePt& tp = pts[static_cast<size_t>(cell)];
        rowcol_t row = layout->rowFromCell(cell);
        rowcol_t col = layout->colFromCell(cell);

        // dir: 0=north(row-1,higher lat), 1=south(row+1,lower lat),
        //      2=east(col+1,higher lon),  3=west(col-1,lower lon)
        auto checkNeighbor = [&](rowcol_t nr, rowcol_t nbrCol, int dir) -> std::string {
            if (nr < 0 || nr >= nrow || nbrCol < 0 || nbrCol >= ncol) return "no_neighbor";
            cell_t nb = layout->cellFromRowCol(nr, nbrCol);
            const TilePt& nbPt = pts[static_cast<size_t>(nb)];
            if (!tp.valid || !nbPt.valid) return "no_neighbor";

            double d = haversineMetres(tp.lon, tp.lat, nbPt.lon, nbPt.lat);
            double ratio = (medianDist > 0.0) ? d / medianDist : 1.0;

            bool dirOk = true;
            if (dir == 0) dirOk = nbPt.lat > tp.lat; // north: higher latitude
            if (dir == 1) dirOk = nbPt.lat < tp.lat; // south: lower latitude
            if (dir == 2) dirOk = nbPt.lon > tp.lon; // east:  higher longitude
            if (dir == 3) dirOk = nbPt.lon < tp.lon; // west:  lower longitude

            if (!dirOk || ratio > 10.0) return "error";
            if (ratio > 2.0) return "warning";
            return "ok";
        };

        std::string chkN = checkNeighbor(row - 1, col,     0);
        std::string chkS = checkNeighbor(row + 1, col,     1);
        std::string chkE = checkNeighbor(row,     col + 1, 2);
        std::string chkW = checkNeighbor(row,     col - 1, 3);

        // Max ratio among all neighbors
        double maxRatio = 0.0;
        auto updateMaxRatio = [&](rowcol_t nr, rowcol_t nbrCol2) {
            if (nr < 0 || nr >= nrow || nbrCol2 < 0 || nbrCol2 >= ncol) return;
            cell_t nb = layout->cellFromRowCol(nr, nbrCol2);
            if (!tp.valid || !pts[static_cast<size_t>(nb)].valid) return;
            double d = haversineMetres(tp.lon, tp.lat,
                pts[static_cast<size_t>(nb)].lon, pts[static_cast<size_t>(nb)].lat);
            if (medianDist > 0.0) maxRatio = std::max(maxRatio, d / medianDist);
        };
        updateMaxRatio(row - 1, col);
        updateMaxRatio(row + 1, col);
        updateMaxRatio(row,     col + 1);
        updateMaxRatio(row,     col - 1);

        bool anyError   = (chkN == "error"   || chkS == "error"   ||
                           chkE == "error"   || chkW == "error");
        bool anyWarning = (chkN == "warning" || chkS == "warning" ||
                           chkE == "warning" || chkW == "warning");

        std::string feasibility = "ok";
        std::string notes;
        if (anyError) {
            feasibility = "error";
            notes = "Spatial relationship with neighbor is anomalous (>10x expected or wrong direction).";
            state().errorCount++;
        } else if (anyWarning) {
            feasibility = "warning";
            notes = "Spacing to neighbor >2x median (possible projection distortion).";
            state().warningCount++;
        }

        int isOutlier = anyError ? 1 : 0;

        gpkg.updateTileProjValidation(static_cast<size_t>(cell),
            tp.lon, tp.lat,
            chkN, chkS, chkE, chkW,
            maxRatio, isOutlier,
            feasibility, notes);
    }

    proj_destroy(xfN);

    // Suppress unused warning for log variable if no errors/warnings above were triggered
    (void)log;
}

// ─── 8G — Aggregate summary ─────────────────────────────────────────────────

void CrsValidator::writeSummary(ParameterManager& pm)
{
    (void)pm;
    LazuliLogger& log = LazuliLogger::getLogger();
    DiagnosticGeopackage& gpkg = DiagnosticGeopackage::get();

    const RunState& s = state();

    std::string summary;
    std::ostringstream oss;

    if (s.errorCount == 0 && s.warningCount == 0) {
        summary = "ok";
        oss << "All CRS validation checks passed.";
    } else if (s.errorCount > 0) {
        summary = "errors";
        oss << "CRS validation: " << s.errorCount << " error(s), "
            << s.warningCount << " warning(s). Review Cat8 columns in lazuli_diagnostics.gpkg.";
    } else {
        summary = "warnings";
        oss << "CRS validation: " << s.warningCount << " warning(s). "
            << "Review Cat8 columns in lazuli_diagnostics.gpkg.";
    }

    std::string msg = oss.str();
    if (s.errorCount > 0 || s.warningCount > 0) {
        log.logWarning("Cat8G: " + msg);
    } else {
        log.logMessage("Cat8G: " + msg);
    }

    gpkg.addOutputCrsConfigRow("crs_validation_summary", summary + " — " + msg);
}

// ─── QA-PDF integration ─────────────────────────────────────────────────────

namespace {

// One group of files sharing a practically-equivalent CRS.
struct CrsGroup {
    CoordRef crs;                       // representative CRS for the group
    std::vector<size_t> indices;        // indices in the source vector
};

// Bucket files into groups using CoordRef::isConsistent as the equivalence relation.
// `crs_at(i)` returns the CRS for the i-th file; we walk N files and assign each to
// the first existing group whose representative is consistent. O(N * K) where K =
// number of distinct CRS groups (typically 1–3 in practice).
template <typename CrsGetter>
std::vector<CrsGroup> bucketByConsistentCrs(size_t n, CrsGetter crs_at)
{
    std::vector<CrsGroup> groups;
    for (size_t i = 0; i < n; ++i) {
        const CoordRef& c = crs_at(i);
        bool placed = false;
        for (auto& g : groups) {
            if (g.crs.isConsistent(c)) {
                g.indices.push_back(i);
                placed = true;
                break;
            }
        }
        if (!placed) {
            groups.push_back(CrsGroup{ c, { i } });
        }
    }
    // Largest group first — makes "dominant" the obvious first row.
    std::sort(groups.begin(), groups.end(),
        [](const CrsGroup& a, const CrsGroup& b) { return a.indices.size() > b.indices.size(); });
    return groups;
}

std::string formatLinearUnit(const std::optional<LinearUnit>& u)
{
    if (!u.has_value()) return "(angular)";
    if (u->isUnknown()) return "unknown";
    return u->name();
}

std::string formatZUnit(const CoordRef& c)
{
    if (c.isEmpty()) return "unknown";
    const LinearUnit& z = c.getZUnits();
    if (z.isUnknown()) return "unknown";
    return z.name();
}

// Render one paragraph per CRS group, with file count, name, EPSG, units.
// Uses writeTextBlockWithWrap so we render in the standard Times font (no
// dependency on libharu's Courier base font, which our build cannot bind).
void emitCrsInventoryLines(MetadataPdf& pdf,
                           const std::vector<CrsGroup>& groups,
                           const char* kindLabel)
{
    if (groups.empty()) {
        pdf.writeTextBlockWithWrap(std::string("No ") + kindLabel + " files were detected.");
        pdf.blankLine();
        return;
    }
    for (const auto& g : groups) {
        std::string name = g.crs.isEmpty() ? "(none in header)" : g.crs.getShortName();
        std::string epsg = g.crs.isEmpty() ? "(no EPSG)"        : g.crs.getEPSG();
        std::ostringstream oss;
        oss << g.indices.size() << " " << kindLabel << " files: " << name
            << " [" << epsg << "; XY " << formatLinearUnit(g.crs.getXYLinearUnits())
            << "; Z " << formatZUnit(g.crs) << "]";
        pdf.writeTextBlockWithWrap(oss.str());
    }
    pdf.blankLine();
}

// Comment paragraph summarising whether the groups are practically equivalent.
// If a single group exists, declare equivalent. If multiple groups exist, declare
// "practically different" iff the dominant group's CRS is NOT consistent with at
// least one other group's CRS (i.e. they cannot be substituted for each other).
void emitEquivalenceComment(MetadataPdf& pdf,
                            const std::vector<CrsGroup>& groups,
                            const char* kindLabel)
{
    if (groups.empty()) return;
    std::ostringstream oss;
    const size_t total = std::accumulate(groups.begin(), groups.end(), size_t{0},
        [](size_t a, const CrsGroup& g) { return a + g.indices.size(); });
    if (groups.size() == 1) {
        oss << "All " << total << " " << kindLabel << " files share a single CRS — "
            << "practically equivalent for downstream processing.";
    } else {
        const CoordRef& dom = groups.front().crs;
        bool anyDifferent = false;
        for (size_t i = 1; i < groups.size(); ++i) {
            if (!dom.isConsistent(groups[i].crs)) { anyDifferent = true; break; }
        }
        oss << groups.size() << " distinct CRS groups were detected across " << total
            << " " << kindLabel << " files. ";
        if (anyDifferent) {
            oss << "These are practically different — the run will need either a CRS "
                "override (Las Files / Ground Model tab) or reprojection to align them.";
        } else {
            oss << "Lazuli considers these practically equivalent (different WKT serialisations of the same CRS).";
        }
    }
    pdf.writeTextBlockWithWrap(oss.str());
    pdf.blankLine();
}

} // anonymous namespace

void CrsValidator::describeInPdf(MetadataPdf& pdf, ParameterManager& pm)
{
    pdf.writeSubsectionTitle("CRS Inventory — LAS Files");
    {
        const auto& exts = pm.lasExtents();
        std::vector<CrsGroup> groups = bucketByConsistentCrs(
            exts.size(),
            [&](size_t i) -> const CoordRef& { return exts[i].crs(); });
        emitCrsInventoryLines(pdf, groups, "LAS");
        emitEquivalenceComment(pdf, groups, "LAS");
    }

    pdf.writeSubsectionTitle("CRS Inventory — DEM Files");
    {
        const auto& dfas = pm.getParam<DemParameter>().demFileAligns();
        std::vector<CrsGroup> groups = bucketByConsistentCrs(
            dfas.size(),
            [&](size_t i) -> const CoordRef& { return dfas[i].align.crs(); });
        emitCrsInventoryLines(pdf, groups, "DEM");
        emitEquivalenceComment(pdf, groups, "DEM");
    }

    // Cross-check: are LAS and DEM CRS groups consistent with each other?
    {
        const auto& exts = pm.lasExtents();
        const auto& dfas = pm.getParam<DemParameter>().demFileAligns();
        if (!exts.empty() && !dfas.empty()) {
            const CoordRef& lasDom = exts.front().crs();
            const CoordRef& demDom = dfas.front().align.crs();
            bool cross = lasDom.isEmpty() || demDom.isEmpty() || lasDom.isConsistent(demDom);
            std::ostringstream oss;
            if (cross) {
                oss << "LAS dominant CRS (" << (lasDom.isEmpty() ? "(none)" : lasDom.getEPSG())
                    << ") and DEM dominant CRS (" << (demDom.isEmpty() ? "(none)" : demDom.getEPSG())
                    << ") are practically consistent.";
            } else {
                oss << "LAS dominant CRS (" << lasDom.getEPSG()
                    << ") and DEM dominant CRS (" << demDom.getEPSG()
                    << ") are NOT practically consistent. Lazuli will need a CRS override "
                       "on one side, or a reprojection, to align them. This is a common "
                       "source of the 'Same as Las Files is an invalid option for dem units' error.";
            }
            pdf.writeTextBlockWithWrap(oss.str());
            pdf.blankLine();
        }
    }
}

} // namespace lazuli
