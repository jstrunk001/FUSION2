#ifndef FUSION_ACQUISITION_GROUNDLOOKUP_H
#define FUSION_ACQUISITION_GROUNDLOOKUP_H

#include "fusion/acquisition/PointFileRun.h"
#include "fusion/cli/ZTransform.h"
#include "fusion/raster/GDALRaster.h"

#include <memory>
#include <optional>
#include <string>

namespace fusion::acquisition {

// Heights above a ground raster, computed as gridmetrics computes them: the
// ground is sampled bilinearly (at the point converted to the raster's own CRS
// when that differs), /zmult_ground and /zshift_ground are applied to it, it
// is subtracted, and /zmult and /zshift are applied to the difference. Without
// a ground raster the input Z takes the place of the difference.
class GroundLookup {
public:
    // groundPath may be empty, a raster, or a folder of rasters. warning gets
    // a line for the user when the raster is in another CRS than the points.
    bool Open(const std::string& groundPath, const fusion::cli::CrsOptions& crs, const RunInputs& inputs,
              const fusion::cli::ZTransform& heightTransform, const fusion::cli::ZTransform& groundTransform,
              std::string& warning, std::string& error);

    // Empty where the ground raster has no value. Safe to call from several threads.
    std::optional<double> Height(double x, double y, double z) const;

private:
    fusion::raster::GDALRaster m_raster;
    std::unique_ptr<fusion::raster::BilinearSampler> m_sampler;
    fusion::cli::ZTransform m_heightTransform;
    fusion::cli::ZTransform m_groundTransform;
};

} // namespace fusion::acquisition

#endif // FUSION_ACQUISITION_GROUNDLOOKUP_H
