#ifndef FUSION_CUDA_GRIDMETRICS_CUDA_H
#define FUSION_CUDA_GRIDMETRICS_CUDA_H

#include <cstdint>
#include <vector>

namespace fusion::cuda {

// Check whether CUDA device execution is compiled and available at runtime
bool IsCudaAvailable();

// Sorts every segment of values in ascending order on the GPU, in place.
// segmentOffsets holds one entry per segment plus a final end entry: segment
// s is values[segmentOffsets[s] .. segmentOffsets[s + 1]). gridmetrics /gpu
// packs each grid cell's heights into one segment, sorts them all here, and
// then computes the metrics with ComputePointStatBundleFromSorted(), the same
// code the CPU path uses after its own sort, so /gpu changes speed only.
// Returns false when CUDA is not compiled in, no device is present, or a CUDA
// call fails; every segment then still holds its own values, possibly
// unsorted, and the caller sorts on the CPU instead.
bool SortSegmentsOnGpu(std::vector<float>& values, const std::vector<int64_t>& segmentOffsets);

} // namespace fusion::cuda

#endif // FUSION_CUDA_GRIDMETRICS_CUDA_H
