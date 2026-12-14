// Adapted from Lapis's CoordTransform (https://github.com/jontkane/Lapis); the
// University of Washington notice is in ProjSupport.h and NOTICE.md.
#include "fusion/crs/CoordTransform.h"

#include "ProjSupport.h"

#include <cmath>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fusion::crs {

using detail::SharedPJ;
using detail::ThreadContext;
using detail::MakeSharedPJ;

struct CoordTransform::Impl {
    // the normalized operation (x = east or longitude, y = north or latitude)
    SharedPJ operation;
};

namespace {

// A PROJ operation object must not be used by two threads at once, and PROJ
// serializes calls that share one, which made reprojection the scaling limit
// in Lapis when every thread used the same object. Each thread therefore
// keeps its own clone of each operation, made on first use.
struct ThreadClones {
    std::unordered_map<const PJ*, PJ*> clones;
    ThreadClones() = default;
    ThreadClones(const ThreadClones&) = delete;
    ThreadClones& operator=(const ThreadClones&) = delete;
    ~ThreadClones() {
        for (auto& entry : clones) {
            if (entry.second != nullptr) {
                proj_destroy(entry.second);
            }
        }
    }

    PJ* CloneFor(const PJ* original) {
        PJ*& clone = clones[original];
        if (clone == nullptr) {
            // cloning reads the shared original; do it one thread at a time
            static std::mutex cloneMutex;
            std::lock_guard<std::mutex> lock(cloneMutex);
            clone = proj_clone(ThreadContext(), original);
        }
        return clone;
    }
};

ThreadClones& ClonesOfThisThread() {
    thread_local ThreadClones clones;
    return clones;
}

struct PairHash {
    size_t operator()(const std::pair<size_t, size_t>& pair) const {
        return pair.first ^ (pair.second << 1);
    }
};

std::string UnitText(const LinearUnit& unit) {
    return unit.IsKnown() ? unit.name : std::string("unknown unit");
}

} // namespace

CoordTransform::CoordTransform(const CoordRef& src, const CoordRef& dst)
    : m_source(src), m_destination(dst), m_impl(new Impl()) {

    // 1. heights: a unit factor, only when both units are known and differ
    LinearUnit sourceZ = src.ZUnit();
    LinearUnit destinationZ = dst.ZUnit();
    if (sourceZ.IsKnown() && destinationZ.IsKnown() && !sourceZ.SameLengthAs(destinationZ)) {
        m_needsZConversion = true;
        m_zFactor = sourceZ.metersPerUnit / destinationZ.metersPerUnit;
    }

    // 2. horizontal: only when the two systems differ
    m_needsHorizontal = !src.IsConsistentHoriz(dst);
    if (!m_needsHorizontal) {
        return;
    }

    // 3. build the operation from the horizontal parts of both CRSs, so a
    //    vertical part never turns it into a three-dimensional operation
    PJ_CONTEXT* context = ThreadContext();
    SharedPJ sourceHorizontal = src.GetImpl() ? detail::HorizontalPart(src.GetImpl()->crs) : SharedPJ();
    SharedPJ destinationHorizontal = dst.GetImpl() ? detail::HorizontalPart(dst.GetImpl()->crs) : SharedPJ();
    if (!sourceHorizontal || !destinationHorizontal) {
        m_error = "a coordinate system has no horizontal part";
        return;
    }
    SharedPJ raw = MakeSharedPJ(proj_create_crs_to_crs_from_pj(
        context, sourceHorizontal.get(), destinationHorizontal.get(), nullptr, nullptr));
    if (!raw) {
        m_error = std::string("PROJ found no transformation from '") + src.Name() + "' to '" + dst.Name() + "': "
                  + proj_context_errno_string(context, proj_context_errno(context));
        return;
    }

    // 4. what PROJ says about the operation, read before normalizing
    m_isBallpark = proj_coordoperation_has_ballpark_transformation(context, raw.get()) != 0;
    m_accuracyMeters = proj_coordoperation_get_accuracy(context, raw.get());
    PJ_PROJ_INFO info = proj_pj_info(raw.get());
    if (info.description != nullptr) {
        m_operationName = info.description;
    }

    m_impl->operation = MakeSharedPJ(proj_normalize_for_visualization(context, raw.get()));
    if (!m_impl->operation) {
        m_error = "PROJ could not set the axis order of the transformation";
    }
}

CoordTransform::~CoordTransform() = default;

const CoordTransform& CoordTransform::Get(const CoordRef& src, const CoordRef& dst) {
    static std::mutex cacheMutex;
    static std::unordered_map<std::pair<size_t, size_t>, std::vector<std::unique_ptr<CoordTransform>>, PairHash> cache;

    std::pair<size_t, size_t> key(src.Hash(), dst.Hash());
    std::lock_guard<std::mutex> lock(cacheMutex);
    std::vector<std::unique_ptr<CoordTransform>>& bucket = cache[key];
    for (const std::unique_ptr<CoordTransform>& existing : bucket) {
        if (existing->m_source.SameDefinitionAs(src) && existing->m_destination.SameDefinitionAs(dst)) {
            return *existing;
        }
    }
    bucket.push_back(std::unique_ptr<CoordTransform>(new CoordTransform(src, dst)));
    return *bucket.back();
}

size_t CoordTransform::Transform(double* x, double* y, double* z, size_t count, size_t strideBytes) const {
    size_t failed = 0;
    if (count == 0 || !IsValid()) {
        return failed;
    }

    // 1. horizontal
    if (m_needsHorizontal) {
        PJ* local = ClonesOfThisThread().CloneFor(m_impl->operation.get());
        proj_trans_generic(local, PJ_FWD,
                           x, strideBytes, count,
                           y, strideBytes, count,
                           nullptr, 0, 0,
                           nullptr, 0, 0);
        const char* xBytes = reinterpret_cast<const char*>(x);
        for (size_t point_i = 0; point_i < count; ++point_i) {
            double transformedX = *reinterpret_cast<const double*>(xBytes + point_i * strideBytes);
            if (!std::isfinite(transformedX)) {
                ++failed;
            }
        }
    }

    // 2. heights
    if (m_needsZConversion && z != nullptr) {
        char* zBytes = reinterpret_cast<char*>(z);
        for (size_t point_i = 0; point_i < count; ++point_i) {
            double* height = reinterpret_cast<double*>(zBytes + point_i * strideBytes);
            *height *= m_zFactor;
        }
    }
    return failed;
}

bool CoordTransform::TransformExtent(double minX, double minY, double maxX, double maxY,
                                     double& outMinX, double& outMinY, double& outMaxX, double& outMaxY,
                                     int densifyPoints) const {
    if (!IsValid()) {
        return false;
    }
    if (!m_needsHorizontal) {
        outMinX = minX;
        outMinY = minY;
        outMaxX = maxX;
        outMaxY = maxY;
        return true;
    }
    PJ* local = ClonesOfThisThread().CloneFor(m_impl->operation.get());
    int ok = proj_trans_bounds(ThreadContext(), local, PJ_FWD,
                               minX, minY, maxX, maxY,
                               &outMinX, &outMinY, &outMaxX, &outMaxY,
                               densifyPoints);
    return ok != 0 && std::isfinite(outMinX) && std::isfinite(outMaxX)
           && std::isfinite(outMinY) && std::isfinite(outMaxY);
}

std::string CoordTransform::Describe() const {
    std::string text = m_source.Codes() + " (" + UnitText(m_source.ZUnit()) + " heights) to "
                       + m_destination.Codes() + " (" + UnitText(m_destination.ZUnit()) + " heights)";
    if (!m_needsHorizontal) {
        text += "; horizontal coordinates unchanged";
    } else {
        text += "; PROJ operation: " + (m_operationName.empty() ? std::string("unnamed") : m_operationName);
        if (m_isBallpark) {
            text += "; approximate (no datum transformation available)";
        } else if (m_accuracyMeters >= 0.0) {
            text += "; stated accuracy " + std::to_string(m_accuracyMeters) + " m";
        }
    }
    if (m_needsZConversion) {
        text += "; heights multiplied by " + std::to_string(m_zFactor);
    }
    return text;
}

} // namespace fusion::crs
