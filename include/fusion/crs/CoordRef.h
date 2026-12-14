#ifndef FUSION_CRS_COORDREF_H
#define FUSION_CRS_COORDREF_H

#include <memory>
#include <optional>
#include <string>

// A coordinate reference system (CRS) as FUSION2 sees it: what a point cloud
// or raster declares, or what the user asks for with /outcrs. The design
// follows Lapis's CoordRef (https://github.com/jontkane/Lapis, BSD 3-clause,
// copyright University of Washington); see NOTICE.md.

namespace fusion::crs {

// A unit of length. metersPerUnit is 0 when the unit is not known.
struct LinearUnit {
    std::string name;
    double metersPerUnit{0.0};

    bool IsKnown() const { return metersPerUnit > 0.0; }

    // True when both units are known and have the same length. The
    // tolerance is far below the 2 parts per million that separates the
    // international foot from the US survey foot, so those two differ.
    bool SameLengthAs(const LinearUnit& other) const;
};

class CoordRef {
public:
    // An empty CRS: nothing is known about the coordinates.
    CoordRef();

    // Builds a CRS from user text. Accepted forms: "EPSG:26910", a compound
    // "EPSG:26910+5703", WKT (any version), a PROJ string, the path of a
    // .prj file, or the path of a raster or vector file whose own CRS is
    // used. Returns an empty CoordRef and fills error on failure.
    static CoordRef FromText(const std::string& text, std::string& error);

    bool IsEmpty() const;

    // Short human name, such as "NAD83 / UTM zone 10N"; "Unknown" if empty.
    std::string Name() const;

    // Authority codes, such as "EPSG:26910" or "EPSG:6339+5703". A part with
    // no code in the database reads "Unknown" ("EPSG:26910+Unknown").
    std::string Codes() const;

    // The complete definition as WKT2, which GDAL reads; empty if empty.
    std::string WKT() const;

    // True when the horizontal coordinates are lengths (UTM, state plane)
    // and not angles (latitude and longitude).
    bool IsProjected() const;

    // Unit of the horizontal axes. Empty when they are angles. A CRS that
    // is itself empty returns an unknown unit.
    std::optional<LinearUnit> XYUnit() const;

    // Unit of heights: the unit of the vertical CRS when there is one,
    // otherwise the unit of the horizontal axes (the usual case for LAS
    // files that declare only a projected CRS). Unknown when neither exists.
    LinearUnit ZUnit() const;

    // Replaces the height unit (for example from a user option).
    void SetZUnit(const LinearUnit& unit);

    // True when the CRS includes a vertical part.
    bool HasVerticalCrs() const;

    // Name of the vertical part ("NAVD88 height"), or empty.
    std::string VerticalName() const;

    // True when two horizontal systems put the same point at the same
    // coordinates, so no transformation is needed. An empty CRS is
    // consistent with everything. Definitions that differ only in rounded
    // parameters (an ellipsoid flattening written as 298.257222096 instead of
    // 298.257222101, which some LAS writers do) count as consistent when no
    // point moves more than 1 mm.
    bool IsConsistentHoriz(const CoordRef& other) const;

    // True when the two height units are the same, or when either is unknown.
    bool IsConsistentZUnits(const CoordRef& other) const;

    // Identity for caching: horizontal and vertical definition plus height unit.
    bool SameDefinitionAs(const CoordRef& other) const;
    size_t Hash() const;

    struct Impl;
    const std::shared_ptr<const Impl>& GetImpl() const { return m_impl; }

private:
    explicit CoordRef(std::shared_ptr<const Impl> impl);
    std::shared_ptr<const Impl> m_impl;
};

} // namespace fusion::crs

#endif // FUSION_CRS_COORDREF_H
