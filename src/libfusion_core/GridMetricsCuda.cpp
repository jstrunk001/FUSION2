// GridMetricsCuda.cpp : Host wrapper for the GPU per-cell height sort used by gridmetrics /gpu
//
#include "fusion/cuda/GridMetricsCuda.h"

#if defined(FUSION_HAS_CUDA)
extern "C" bool LaunchCudaSortSegments(float* h_values, const int64_t* h_offsets, int64_t numSegments);
#endif

namespace fusion::cuda {

bool SortSegmentsOnGpu(std::vector<float>& values, const std::vector<int64_t>& segmentOffsets) {
    // 1. check the offsets describe the whole array
    if (segmentOffsets.empty() || segmentOffsets.front() != 0 ||
        segmentOffsets.back() != static_cast<int64_t>(values.size())) {
        return false;
    }
    int64_t numSegments = static_cast<int64_t>(segmentOffsets.size()) - 1;

    // 2. sort on the device when CUDA is compiled in
#if defined(FUSION_HAS_CUDA)
    return LaunchCudaSortSegments(values.data(), segmentOffsets.data(), numSegments);
#else
    (void)numSegments;
    return false;
#endif
}

} // namespace fusion::cuda
