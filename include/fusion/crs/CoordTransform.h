#ifndef FUSION_CRS_COORDTRANSFORM_H
#define FUSION_CRS_COORDTRANSFORM_H

#include "fusion/crs/CoordRef.h"

#include <cstddef>
#include <memory>
#include <string>

// Moves coordinates from one CRS to another. Horizontal coordinates go
// through PROJ; heights are only multiplied by a unit factor (feet to meters,
// say). Vertical datums (NAVD88, ellipsoid height) are NOT shifted.
//
// Design follows Lapis's CoordTransform and CoordTransformFactory
// (https://github.com/jontkane/Lapis, BSD 3-clause, copyright University of
// Washington); see NOTICE.md.

namespace fusion::crs {

class CoordTransform {
public:
    // The transform from src to dst. One object is built per pair of
    // definitions, kept for the life of the process, and shared by all
    // threads, so the reference stays valid. Check IsValid() before use.
    static const CoordTransform& Get(const CoordRef& src, const CoordRef& dst);

    // False when PROJ could not build a transformation; Error() says why.
    bool IsValid() const { return m_error.empty(); }
    const std::string& Error() const { return m_error; }

    // True when x and y must be moved (the horizontal systems differ).
    bool NeedsHorizontal() const { return m_needsHorizontal; }

    // True when heights must be multiplied by ZFactor().
    bool NeedsZConversion() const { return m_needsZConversion; }
    double ZFactor() const { return m_zFactor; }

    // True when neither x/y nor z change; Transform() is then a no-op.
    bool IsIdentity() const { return !m_needsHorizontal && !m_needsZConversion; }

    // Transforms count points in place. x, y and z point at the first
    // element of each coordinate, and strideBytes is the distance in bytes
    // from one point's coordinate to the next point's (sizeof(PointRecord)
    // for an array of points, sizeof(double) for plain arrays). z may be
    // null. Safe to call from several threads at once. Returns the number of
    // points PROJ could not transform; their x and y are set to infinity.
    size_t Transform(double* x, double* y, double* z, size_t count, size_t strideBytes) const;

    // The smallest box in the destination system that holds the source box.
    // Each edge is sampled at densifyPoints places so a curved edge is not
    // cut short. Returns false when the box cannot be transformed.
    bool TransformExtent(double minX, double minY, double maxX, double maxY,
                         double& outMinX, double& outMinY, double& outMaxX, double& outMaxY,
                         int densifyPoints = 21) const;

    // True when PROJ found no real operation between the two datums and
    // assumed they are equal ("ballpark"). Coordinates can then be off by
    // meters. False when horizontal coordinates need no transformation.
    bool IsBallpark() const { return m_isBallpark; }

    // The accuracy PROJ states for the chosen operation, in meters; negative
    // when PROJ does not say.
    double AccuracyMeters() const { return m_accuracyMeters; }

    // One line naming both systems, the units, and the PROJ operation.
    std::string Describe() const;

    const CoordRef& Source() const { return m_source; }
    const CoordRef& Destination() const { return m_destination; }

    ~CoordTransform();
    CoordTransform(const CoordTransform&) = delete;
    CoordTransform& operator=(const CoordTransform&) = delete;

private:
    CoordTransform(const CoordRef& src, const CoordRef& dst);

    struct Impl;
    CoordRef m_source;
    CoordRef m_destination;
    bool m_needsHorizontal{false};
    bool m_needsZConversion{false};
    double m_zFactor{1.0};
    bool m_isBallpark{false};
    double m_accuracyMeters{-1.0};
    std::string m_operationName;
    std::string m_error;
    std::unique_ptr<Impl> m_impl;
};

} // namespace fusion::crs

#endif // FUSION_CRS_COORDTRANSFORM_H
