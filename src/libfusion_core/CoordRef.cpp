// Adapted from Lapis's CoordRef (https://github.com/jontkane/Lapis); the
// University of Washington notice is in ProjSupport.h and NOTICE.md.
#include "fusion/crs/CoordRef.h"

#include "ProjSupport.h"

#include <gdal_priv.h>
#include <ogr_spatialref.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <utility>

namespace fusion::crs {

using detail::SharedPJ;
using detail::ThreadContext;
using detail::MakeSharedPJ;

bool LinearUnit::SameLengthAs(const LinearUnit& other) const {
    if (!IsKnown() || !other.IsKnown()) {
        return false;
    }
    double largest = std::max(metersPerUnit, other.metersPerUnit);
    return std::fabs(metersPerUnit - other.metersPerUnit) <= 1e-8 * largest;
}

namespace {

std::string Trim(const std::string& text) {
    size_t first = 0;
    while (first < text.size() && std::isspace(static_cast<unsigned char>(text[first]))) {
        ++first;
    }
    size_t last = text.size();
    while (last > first && std::isspace(static_cast<unsigned char>(text[last - 1]))) {
        --last;
    }
    return text.substr(first, last - first);
}

std::string Lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// Unit of the first axis of a CRS. Only meaningful for a linear axis.
LinearUnit FirstAxisUnit(const SharedPJ& crs) {
    LinearUnit unit;
    if (!crs) {
        return unit;
    }
    PJ_CONTEXT* context = ThreadContext();
    SharedPJ coordinateSystem = MakeSharedPJ(proj_crs_get_coordinate_system(context, crs.get()));
    if (!coordinateSystem) {
        return unit;
    }
    double factor = 0.0;
    const char* name = nullptr;
    int ok = proj_cs_get_axis_info(context, coordinateSystem.get(), 0,
                                   nullptr, nullptr, nullptr,
                                   &factor, &name,
                                   nullptr, nullptr);
    if (!ok || name == nullptr) {
        return unit;
    }
    unit.name = name;
    unit.metersPerUnit = factor;
    return unit;
}

bool IsProjectedCrs(const SharedPJ& horizontal) {
    return horizontal && proj_get_type(horizontal.get()) == PJ_TYPE_PROJECTED_CRS;
}

// Authority code of one CRS, "EPSG:26910", or "Unknown". When the CRS has no
// code of its own (it was rebuilt from a LAS header, say) the best database
// match PROJ finds with at least 70% confidence is used.
std::string CodeOf(const SharedPJ& crs) {
    if (!crs) {
        return "Unknown";
    }
    const char* authority = proj_get_id_auth_name(crs.get(), 0);
    const char* code = proj_get_id_code(crs.get(), 0);
    if (authority && code) {
        return std::string(authority) + ":" + code;
    }

    PJ_CONTEXT* context = ThreadContext();
    int* confidence = nullptr;
    PJ_OBJ_LIST* candidates = proj_identify(context, crs.get(), "EPSG", nullptr, &confidence);
    std::string result = "Unknown";
    if (candidates && proj_list_get_count(candidates) > 0 && confidence && confidence[0] >= 70) {
        SharedPJ best = MakeSharedPJ(proj_list_get(context, candidates, 0));
        if (best) {
            const char* bestAuthority = proj_get_id_auth_name(best.get(), 0);
            const char* bestCode = proj_get_id_code(best.get(), 0);
            if (bestAuthority && bestCode) {
                result = std::string(bestAuthority) + ":" + bestCode;
            }
        }
    }
    proj_int_list_destroy(confidence);
    proj_list_destroy(candidates);
    return result;
}

size_t HashOf(const std::string& wkt, const LinearUnit& zUnit) {
    std::string key = wkt + "|" + zUnit.name + "|" + std::to_string(zUnit.metersPerUnit);
    return std::hash<std::string>()(key);
}

std::shared_ptr<const CoordRef::Impl> MakeImpl(const SharedPJ& crs, const LinearUnit* zUnitOverride) {
    auto impl = std::make_shared<CoordRef::Impl>();
    impl->crs = crs;
    impl->horizontal = detail::HorizontalPart(crs);
    impl->vertical = detail::VerticalPart(crs);

    // height unit: the vertical part's unit, else the horizontal axes' unit
    if (zUnitOverride != nullptr) {
        impl->zUnit = *zUnitOverride;
    } else if (impl->vertical) {
        impl->zUnit = FirstAxisUnit(impl->vertical);
    } else if (IsProjectedCrs(impl->horizontal)) {
        impl->zUnit = FirstAxisUnit(impl->horizontal);
    }

    // PROJ object text output has been seen to misbehave when several
    // threads write at once, so it is done under one lock, once, here.
    static std::mutex wktMutex;
    {
        std::lock_guard<std::mutex> lock(wktMutex);
        const char* wkt = proj_as_wkt(ThreadContext(), crs.get(), PJ_WKT2_2019, nullptr);
        if (wkt != nullptr) {
            impl->wkt = wkt;
        }
    }
    impl->hash = HashOf(impl->wkt, impl->zUnit);
    return impl;
}

// The longitude/latitude box where a CRS is meant to be used. The CRS's own
// area of use is tried first; when it has none, the box comes from the
// database entry of the CRS's authority code, and failing that from the
// database CRS that PROJ identifies as the best match (at least 70%).
bool AreaOfUseOrLookup(const SharedPJ& crs, double& west, double& south, double& east, double& north) {
    PJ_CONTEXT* context = ThreadContext();

    // 1. the CRS's own area of use
    if (proj_get_area_of_use(context, crs.get(), &west, &south, &east, &north, nullptr)) {
        return true;
    }

    // 2. the database entry for the CRS's authority code
    const char* authority = proj_get_id_auth_name(crs.get(), 0);
    const char* code = proj_get_id_code(crs.get(), 0);
    if (authority && code) {
        SharedPJ fromDatabase = MakeSharedPJ(proj_create_from_database(context, authority, code, PJ_CATEGORY_CRS, 0, nullptr));
        if (fromDatabase && proj_get_area_of_use(context, fromDatabase.get(), &west, &south, &east, &north, nullptr)) {
            return true;
        }
    }

    // 3. the best database match PROJ can identify
    int* confidence = nullptr;
    PJ_OBJ_LIST* candidates = proj_identify(context, crs.get(), "EPSG", nullptr, &confidence);
    bool hasArea = false;
    if (candidates && proj_list_get_count(candidates) > 0 && confidence && confidence[0] >= 70) {
        SharedPJ best = MakeSharedPJ(proj_list_get(context, candidates, 0));
        hasArea = best && proj_get_area_of_use(context, best.get(), &west, &south, &east, &north, nullptr);
    }
    proj_int_list_destroy(confidence);
    proj_list_destroy(candidates);
    return hasArea;
}

// True when two horizontal CRSs put the same point at the same coordinates.
// Some LAS writers emit a standard CRS with its parameters rounded (an
// ellipsoid inverse flattening of 298.257222096 instead of 298.257222101, a
// central meridian of -119.99999999999999 instead of -120). PROJ's strict
// equivalence test rejects those, which would reproject data that is already
// in the right system. This test moves a 5 x 5 grid of points across the
// CRS's area of use from one CRS to the other and accepts the pair when no
// point moves more than 1 mm (projected) or 1e-8 degrees (geographic). A real
// difference in datum, projection, or units moves points much further.
bool HorizontalCrsPlacePointsAlike(const SharedPJ& first, const SharedPJ& second) {
    PJ_CONTEXT* context = ThreadContext();

    // 1. a longitude/latitude box to sample
    double west = 0, south = 0, east = 0, north = 0;
    bool hasArea = AreaOfUseOrLookup(first, west, south, east, north);
    if (!hasArea) {
        hasArea = AreaOfUseOrLookup(second, west, south, east, north);
    }
    bool isUsableBox = hasArea && west != east && south < north;
    if (!isUsableBox) {
        return false;
    }
    // an area that crosses the 180th meridian has west > east; unwrap it so
    // east is past 180 degrees, and wrap each sample longitude back below
    if (west > east) {
        east += 360;
    }

    // 2. the transforms: the first CRS's own geographic CRS to the first CRS
    //    (to place the sample points), and the first CRS to the second
    SharedPJ geodeticFirst = MakeSharedPJ(proj_crs_get_geodetic_crs(context, first.get()));
    SharedPJ geodeticSecond = MakeSharedPJ(proj_crs_get_geodetic_crs(context, second.get()));
    if (!geodeticFirst || !geodeticSecond) {
        return false;
    }

    // when both datums carry an authority code, different codes mean
    // different datums (NAD83 and NAD83(2011), for example), even when no
    // shift grid is installed and the points therefore do not move
    SharedPJ datumFirst = MakeSharedPJ(proj_crs_get_datum_forced(context, geodeticFirst.get()));
    SharedPJ datumSecond = MakeSharedPJ(proj_crs_get_datum_forced(context, geodeticSecond.get()));
    if (datumFirst && datumSecond) {
        const char* authorityFirst = proj_get_id_auth_name(datumFirst.get(), 0);
        const char* codeFirst = proj_get_id_code(datumFirst.get(), 0);
        const char* authoritySecond = proj_get_id_auth_name(datumSecond.get(), 0);
        const char* codeSecond = proj_get_id_code(datumSecond.get(), 0);
        bool hasBothCodes = authorityFirst && codeFirst && authoritySecond && codeSecond;
        if (hasBothCodes) {
            bool isSameDatumCode = std::string(authorityFirst) == std::string(authoritySecond)
                                   && std::string(codeFirst) == std::string(codeSecond);
            if (!isSameDatumCode) {
                return false;
            }
        }
    }

    SharedPJ geoToFirstRaw = MakeSharedPJ(proj_create_crs_to_crs_from_pj(context, geodeticFirst.get(), first.get(), nullptr, nullptr));
    SharedPJ firstToSecondRaw = MakeSharedPJ(proj_create_crs_to_crs_from_pj(context, first.get(), second.get(), nullptr, nullptr));
    if (!geoToFirstRaw || !firstToSecondRaw) {
        return false;
    }
    // a "ballpark" step means PROJ found no real transformation between two
    // different datums and assumed none; the CRSs still differ
    if (proj_coordoperation_has_ballpark_transformation(context, firstToSecondRaw.get())) {
        return false;
    }
    SharedPJ geoToFirst = MakeSharedPJ(proj_normalize_for_visualization(context, geoToFirstRaw.get()));
    SharedPJ firstToSecond = MakeSharedPJ(proj_normalize_for_visualization(context, firstToSecondRaw.get()));
    if (!geoToFirst || !firstToSecond) {
        return false;
    }

    // 3. the tolerance depends on the kind of CRS
    PJ_TYPE firstType = proj_get_type(first.get());
    bool isGeographic = firstType == PJ_TYPE_GEOGRAPHIC_2D_CRS || firstType == PJ_TYPE_GEOGRAPHIC_3D_CRS;
    double tolerance = isGeographic ? 1e-8 : 1e-3;

    // 4. move each grid point from the first CRS to the second, keep the largest shift
    constexpr int pointsPerSide = 5;
    int validPoints = 0;
    double largestShift = 0;
    for (int row_i = 0; row_i < pointsPerSide; ++row_i) {
        for (int col_i = 0; col_i < pointsPerSide; ++col_i) {
            double longitude = west + (east - west) * (col_i + 0.5) / pointsPerSide;
            if (longitude > 180) {
                longitude -= 360;
            }
            double latitude = south + (north - south) * (row_i + 0.5) / pointsPerSide;
            PJ_COORD geographicPoint = proj_coord(longitude, latitude, 0, 0);
            PJ_COORD pointInFirst = proj_trans(geoToFirst.get(), PJ_FWD, geographicPoint);
            if (!std::isfinite(pointInFirst.xy.x) || !std::isfinite(pointInFirst.xy.y)) {
                continue;
            }
            PJ_COORD pointInSecond = proj_trans(firstToSecond.get(), PJ_FWD, pointInFirst);
            if (!std::isfinite(pointInSecond.xy.x) || !std::isfinite(pointInSecond.xy.y)) {
                return false;
            }
            double shift = std::hypot(pointInSecond.xy.x - pointInFirst.xy.x, pointInSecond.xy.y - pointInFirst.xy.y);
            largestShift = std::max(largestShift, shift);
            ++validPoints;
        }
    }

    // 5. accept only when enough points were tested and none moved
    return validPoints >= 4 && largestShift <= tolerance;
}

// Reads the CRS of a raster or vector file as WKT; empty when it has none.
std::string WktFromGdalFile(const std::string& path) {
    detail::ConfigureGdalProjData();
    GDALAllRegister();

    std::string wkt;
    GDALDataset* raster = static_cast<GDALDataset*>(
        GDALOpenEx(path.c_str(), GDAL_OF_RASTER | GDAL_OF_READONLY, nullptr, nullptr, nullptr));
    if (raster != nullptr) {
        const char* text = raster->GetProjectionRef();
        if (text != nullptr) {
            wkt = text;
        }
        GDALClose(raster);
    }
    if (!wkt.empty()) {
        return wkt;
    }

    GDALDataset* vector = static_cast<GDALDataset*>(
        GDALOpenEx(path.c_str(), GDAL_OF_VECTOR | GDAL_OF_READONLY, nullptr, nullptr, nullptr));
    if (vector != nullptr) {
        OGRLayer* layer = vector->GetLayer(0);
        const OGRSpatialReference* reference = layer ? layer->GetSpatialRef() : nullptr;
        if (reference != nullptr) {
            char* exported = nullptr;
            reference->exportToWkt(&exported);
            if (exported != nullptr) {
                wkt = exported;
                CPLFree(exported);
            }
        }
        GDALClose(vector);
    }
    return wkt;
}

struct HorizontalCacheEntry {
    bool result{false};
    // the entry holds both CRS objects, so their addresses (the key) cannot
    // be reused by unrelated CRSs while the entry exists
    std::shared_ptr<const CoordRef::Impl> first;
    std::shared_ptr<const CoordRef::Impl> second;
};

struct PointerPairHash {
    size_t operator()(const std::pair<const void*, const void*>& pair) const {
        size_t h1 = std::hash<const void*>()(pair.first);
        size_t h2 = std::hash<const void*>()(pair.second);
        return h1 ^ (h2 << 1);
    }
};

} // namespace

CoordRef::CoordRef() = default;

CoordRef::CoordRef(std::shared_ptr<const Impl> impl) : m_impl(std::move(impl)) {}

CoordRef CoordRef::FromText(const std::string& text, std::string& error) {
    error.clear();
    std::string definition = Trim(text);
    if (definition.empty()) {
        error = "the coordinate system text is empty";
        return CoordRef();
    }

    // a file: .prj holds WKT; point cloud files are read elsewhere; any other
    // raster or vector file supplies its own CRS
    std::error_code fileError;
    if (std::filesystem::is_regular_file(definition, fileError)) {
        std::string extension = Lower(std::filesystem::path(definition).extension().string());
        if (extension == ".prj") {
            std::ifstream file(definition);
            std::stringstream contents;
            contents << file.rdbuf();
            definition = Trim(contents.str());
        } else if (extension == ".las" || extension == ".laz") {
            error = "'" + text + "' is a point cloud file; use the point cloud reader to get its CRS";
            return CoordRef();
        } else {
            std::string wkt = WktFromGdalFile(definition);
            if (wkt.empty()) {
                error = "'" + text + "' does not declare a coordinate system";
                return CoordRef();
            }
            definition = wkt;
        }
    }

    PJ_CONTEXT* context = ThreadContext();
    SharedPJ crs = MakeSharedPJ(proj_create(context, definition.c_str()));
    if (!crs) {
        error = std::string("PROJ could not read the coordinate system '") + text + "': "
                + proj_context_errno_string(context, proj_context_errno(context));
        return CoordRef();
    }
    if (!proj_is_crs(crs.get())) {
        error = "'" + text + "' is not a coordinate system";
        return CoordRef();
    }
    return CoordRef(MakeImpl(crs, nullptr));
}

bool CoordRef::IsEmpty() const {
    return !m_impl || !m_impl->crs;
}

std::string CoordRef::Name() const {
    if (IsEmpty()) {
        return "Unknown";
    }
    const char* name = proj_get_name(m_impl->crs.get());
    return (name && *name) ? std::string(name) : std::string("Unknown");
}

std::string CoordRef::Codes() const {
    if (IsEmpty()) {
        return "Unknown";
    }
    if (!m_impl->vertical) {
        return CodeOf(m_impl->horizontal);
    }
    std::string horizontalCode = CodeOf(m_impl->horizontal);
    std::string verticalCode = CodeOf(m_impl->vertical);
    size_t colon = verticalCode.find(':');
    if (colon != std::string::npos) {
        verticalCode = verticalCode.substr(colon + 1);
    }
    return horizontalCode + "+" + verticalCode;
}

std::string CoordRef::WKT() const {
    if (IsEmpty()) {
        return std::string();
    }
    return m_impl->wkt;
}

bool CoordRef::IsProjected() const {
    if (IsEmpty()) {
        return false;
    }
    return IsProjectedCrs(m_impl->horizontal);
}

std::optional<LinearUnit> CoordRef::XYUnit() const {
    if (IsEmpty()) {
        return LinearUnit();
    }
    if (!IsProjectedCrs(m_impl->horizontal)) {
        return std::nullopt;
    }
    return FirstAxisUnit(m_impl->horizontal);
}

LinearUnit CoordRef::ZUnit() const {
    if (IsEmpty()) {
        return LinearUnit();
    }
    return m_impl->zUnit;
}

void CoordRef::SetZUnit(const LinearUnit& unit) {
    if (IsEmpty()) {
        return;
    }
    m_impl = MakeImpl(m_impl->crs, &unit);
}

bool CoordRef::HasVerticalCrs() const {
    return !IsEmpty() && m_impl->vertical != nullptr;
}

std::string CoordRef::VerticalName() const {
    if (!HasVerticalCrs()) {
        return std::string();
    }
    const char* name = proj_get_name(m_impl->vertical.get());
    return name ? std::string(name) : std::string();
}

bool CoordRef::IsConsistentHoriz(const CoordRef& other) const {
    if (IsEmpty() || other.IsEmpty()) {
        return true;
    }
    if (m_impl == other.m_impl) {
        return true;
    }

    // 1. identical horizontal definitions need no test
    PJ_CONTEXT* context = ThreadContext();
    if (m_impl->horizontal && other.m_impl->horizontal) {
        int isEquivalent = proj_is_equivalent_to_with_ctx(
            context, m_impl->horizontal.get(), other.m_impl->horizontal.get(), PJ_COMP_EQUIVALENT);
        if (isEquivalent) {
            return true;
        }
    }

    // 2. the cache, keyed on the two CRS objects
    static std::mutex cacheMutex;
    static std::unordered_map<std::pair<const void*, const void*>, HorizontalCacheEntry, PointerPairHash> cache;
    static constexpr size_t maxCacheSize = 1000;

    const void* thisKey = m_impl.get();
    const void* otherKey = other.m_impl.get();
    auto key = std::make_pair(std::min(thisKey, otherKey), std::max(thisKey, otherKey));
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto found = cache.find(key);
        if (found != cache.end()) {
            return found->second.result;
        }
    }

    // 3. the numeric test for definitions that differ only in rounding
    bool result = false;
    if (m_impl->horizontal && other.m_impl->horizontal) {
        result = HorizontalCrsPlacePointsAlike(m_impl->horizontal, other.m_impl->horizontal);
    }

    // 4. store the result with references to both CRS objects
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        if (cache.size() >= maxCacheSize) {
            cache.clear();
        }
        cache[key] = HorizontalCacheEntry{ result, m_impl, other.m_impl };
    }
    return result;
}

bool CoordRef::IsConsistentZUnits(const CoordRef& other) const {
    LinearUnit mine = ZUnit();
    LinearUnit theirs = other.ZUnit();
    if (!mine.IsKnown() || !theirs.IsKnown()) {
        return true;
    }
    return mine.SameLengthAs(theirs);
}

bool CoordRef::SameDefinitionAs(const CoordRef& other) const {
    if (IsEmpty() || other.IsEmpty()) {
        return IsEmpty() && other.IsEmpty();
    }
    return m_impl->hash == other.m_impl->hash && m_impl->wkt == other.m_impl->wkt
           && m_impl->zUnit.name == other.m_impl->zUnit.name
           && m_impl->zUnit.metersPerUnit == other.m_impl->zUnit.metersPerUnit;
}

size_t CoordRef::Hash() const {
    return IsEmpty() ? 0 : m_impl->hash;
}

} // namespace fusion::crs
