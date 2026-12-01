// gridmetrics_cell_sort_cuda.cu : sorts every grid cell's heights on the GPU for gridmetrics /gpu
//
// gridmetrics spends most of its metric time sorting each cell's heights
// before computing percentiles, the mode, and L-moments. With /gpu, all
// cells' heights are packed into one array (one contiguous run, or
// "segment", per cell) and sorted here in a few large batches. The metrics
// are then computed on the CPU by the same code as without /gpu
// (ComputePointStatBundleFromSorted), so both paths give the same values.
//
#include <cuda_runtime.h>
#include <cub/device/device_segmented_sort.cuh>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

// One batch of whole segments that fits in device memory at once
struct SegmentBatch {
    int64_t segmentBegin = 0;  // first segment in the batch
    int64_t segmentEnd = 0;    // one past the last segment in the batch
    int64_t itemBegin = 0;     // first value of the batch in the host array
    int64_t itemCount = 0;     // number of values in the batch
};

// Splits the segments into batches of at most maxItemsPerBatch values each,
// keeping every segment whole. A segment larger than the limit gets a batch
// of its own.
std::vector<SegmentBatch> PlanSegmentBatches(const int64_t* offsets, int64_t numSegments, int64_t maxItemsPerBatch) {
    std::vector<SegmentBatch> batches;
    int64_t segment = 0;
    while (segment < numSegments) {
        SegmentBatch batch;
        batch.segmentBegin = segment;
        batch.itemBegin = offsets[segment];
        while (segment < numSegments) {
            int64_t itemsIfAdded = offsets[segment + 1] - batch.itemBegin;
            bool isBatchEmpty = (segment == batch.segmentBegin);
            if (!isBatchEmpty && itemsIfAdded > maxItemsPerBatch) {
                break;
            }
            segment++;
        }
        batch.segmentEnd = segment;
        batch.itemCount = offsets[segment] - batch.itemBegin;
        batches.push_back(batch);
    }
    return batches;
}

} // namespace

// Sorts each segment of h_values in ascending order, in place. h_offsets has
// numSegments + 1 entries, and segment s is h_values[h_offsets[s] ..
// h_offsets[s + 1]). Returns false when no CUDA device is present or a CUDA
// call fails. Each batch is copied back only after it sorts successfully, so
// on failure every segment still holds its own values (sorted or not), and
// the caller can simply sort on the CPU instead.
extern "C" bool LaunchCudaSortSegments(float* h_values, const int64_t* h_offsets, int64_t numSegments) {
    // 1. check for a device and for work to do
    int deviceCount = 0;
    if (cudaGetDeviceCount(&deviceCount) != cudaSuccess || deviceCount <= 0) {
        return false;
    }
    if (numSegments <= 0 || h_offsets[numSegments] - h_offsets[0] <= 0) {
        return true;
    }

    // 2. size the batches to about 40% of free device memory: 8 bytes per
    //    value for the input and output arrays, plus CUB's working memory;
    //    CUB's item and segment counts are 32-bit, so stay well below that
    size_t freeBytes = 0;
    size_t totalBytes = 0;
    if (cudaMemGetInfo(&freeBytes, &totalBytes) != cudaSuccess) {
        return false;
    }
    int64_t maxItemsPerBatch = static_cast<int64_t>(freeBytes * 0.4 / 12.0);
    maxItemsPerBatch = std::min<int64_t>(maxItemsPerBatch, int64_t{1} << 30);
    maxItemsPerBatch = std::max<int64_t>(maxItemsPerBatch, int64_t{1} << 20);
    std::vector<SegmentBatch> batches = PlanSegmentBatches(h_offsets, numSegments, maxItemsPerBatch);

    // 3. allocate device buffers for the largest batch
    int64_t largestItems = 0;
    int64_t largestSegments = 0;
    for (const auto& batch : batches) {
        largestItems = std::max(largestItems, batch.itemCount);
        largestSegments = std::max(largestSegments, batch.segmentEnd - batch.segmentBegin);
    }
    if (largestItems > INT32_MAX || largestSegments >= INT32_MAX) {
        return false;
    }
    float* d_valuesIn = nullptr;
    float* d_valuesOut = nullptr;
    int* d_offsets = nullptr;
    void* d_cubTemp = nullptr;
    size_t cubTempBytes = 0;
    bool isOk = cudaMalloc(&d_valuesIn, largestItems * sizeof(float)) == cudaSuccess &&
        cudaMalloc(&d_valuesOut, largestItems * sizeof(float)) == cudaSuccess &&
        cudaMalloc(&d_offsets, (largestSegments + 1) * sizeof(int)) == cudaSuccess;

    // 4. sort each batch: upload, sort, download
    std::vector<int> batchOffsets;
    for (size_t batch_i = 0; isOk && batch_i < batches.size(); ++batch_i) {
        const SegmentBatch& batch = batches[batch_i];
        int numBatchItems = static_cast<int>(batch.itemCount);
        int numBatchSegments = static_cast<int>(batch.segmentEnd - batch.segmentBegin);

        // A. segment offsets relative to the start of the batch
        batchOffsets.resize(static_cast<size_t>(numBatchSegments) + 1);
        for (int s = 0; s <= numBatchSegments; ++s) {
            batchOffsets[s] = static_cast<int>(h_offsets[batch.segmentBegin + s] - batch.itemBegin);
        }

        // B. copy the batch's values and offsets to the device
        isOk = cudaMemcpy(d_valuesIn, h_values + batch.itemBegin, batch.itemCount * sizeof(float), cudaMemcpyHostToDevice) == cudaSuccess &&
            cudaMemcpy(d_offsets, batchOffsets.data(), batchOffsets.size() * sizeof(int), cudaMemcpyHostToDevice) == cudaSuccess;
        if (!isOk) {
            break;
        }

        // C. ask CUB how much working memory this batch needs, and grow the buffer if needed
        size_t neededTempBytes = 0;
        isOk = cub::DeviceSegmentedSort::SortKeys(
            nullptr, neededTempBytes, d_valuesIn, d_valuesOut,
            numBatchItems, numBatchSegments, d_offsets, d_offsets + 1) == cudaSuccess;
        if (isOk && neededTempBytes > cubTempBytes) {
            cudaFree(d_cubTemp);
            d_cubTemp = nullptr;
            cubTempBytes = neededTempBytes;
            isOk = cudaMalloc(&d_cubTemp, cubTempBytes) == cudaSuccess;
        }
        if (!isOk) {
            break;
        }

        // D. sort every segment of the batch, then copy the sorted values back
        isOk = cub::DeviceSegmentedSort::SortKeys(
            d_cubTemp, cubTempBytes, d_valuesIn, d_valuesOut,
            numBatchItems, numBatchSegments, d_offsets, d_offsets + 1) == cudaSuccess &&
            cudaDeviceSynchronize() == cudaSuccess &&
            cudaMemcpy(h_values + batch.itemBegin, d_valuesOut, batch.itemCount * sizeof(float), cudaMemcpyDeviceToHost) == cudaSuccess;
    }

    // 5. release device memory
    cudaFree(d_valuesIn);
    cudaFree(d_valuesOut);
    cudaFree(d_offsets);
    cudaFree(d_cubTemp);
    return isOk;
}
