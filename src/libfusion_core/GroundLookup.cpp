#include "fusion/acquisition/GroundLookup.h"

#include "fusion/crs/CoordTransform.h"

#include <cmath>

namespace fusion::acquisition {

bool GroundLookup::Open(const std::string& groundPath, const fusion::cli::CrsOptions& crs, const RunInputs& inputs,
                        const fusion::cli::ZTransform& heightTransform, const fusion::cli::ZTransform& groundTransform,
                        std::string& warning, std::string& error) {
    m_heightTransform = heightTransform;
    m_groundTransform = groundTransform;
    m_sampler.reset();
    if (groundPath.empty()) {
        return true;
    }

    // 1. open the raster and decide whether the points must be converted to look it up
    if (!m_raster.Open(groundPath)) {
        error = "could not open ground raster '" + groundPath + "'";
        return false;
    }
    fusion::cli::CrsOptions::GroundConversion conversion =
        crs.PrepareGroundConversion(inputs.pointsCrs, m_raster.GetInfo().projectionWKT);
    if (!conversion.error.empty()) {
        error = conversion.error;
        return false;
    }
    warning = conversion.warning;

    // 2. hold only the part of the raster under the points, with a margin of two ground cells
    Extent box = inputs.extent;
    if (conversion.IsActive() &&
        !conversion.pointsToGround->TransformExtent(inputs.extent.minX, inputs.extent.minY, inputs.extent.maxX, inputs.extent.maxY,
                                                    box.minX, box.minY, box.maxX, box.maxY)) {
        error = "the extent of the points could not be converted to the ground raster's coordinate system";
        return false;
    }
    double margin = 2.0 * (std::max)(std::abs(m_raster.GetInfo().pixelWidth), std::abs(m_raster.GetInfo().pixelHeight));
    bool isOverlapping = m_raster.SetCacheWindowForExtent(box.minX - margin, box.minY - margin, box.maxX + margin, box.maxY + margin);
    if (!isOverlapping) {
        error = "ground raster '" + groundPath + "' does not cover any of the points";
        return false;
    }

    // 3. read it now, before the worker threads start
    if (m_raster.GetCachedBandData(1) == nullptr) {
        error = "could not read ground raster '" + groundPath + "'";
        return false;
    }
    m_sampler = std::make_unique<fusion::raster::BilinearSampler>(m_raster);
    if (conversion.IsActive()) {
        m_sampler->SetPointConversion(conversion.pointsToGround, conversion.valueFactor);
    }
    return true;
}

std::optional<double> GroundLookup::Height(double x, double y, double z) const {
    if (m_sampler) {
        std::optional<double> ground = m_sampler->Sample(x, y);
        if (!ground.has_value()) {
            return std::nullopt;
        }
        z -= m_groundTransform.Apply(*ground);
    }
    return m_heightTransform.Apply(z);
}

} // namespace fusion::acquisition
