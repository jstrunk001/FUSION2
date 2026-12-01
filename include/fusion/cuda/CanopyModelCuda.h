#ifndef FUSION_CUDA_CANOPYMODEL_CUDA_H
#define FUSION_CUDA_CANOPYMODEL_CUDA_H

#include <cstdint>
#include <vector>

namespace fusion::cuda {

// Check whether CUDA device execution is compiled and available at runtime
bool IsCudaAvailable();

// Builds a canopy height model on the GPU from (cell, height) pairs.
// The caller computes each point's cell index (row * cols + col) and height
// with the same code as the CPU path, and keeps only heights the CPU path
// would store (greater than the nodata value, not NaN). The GPU keeps the
// largest height per cell, negative heights included, and with smoothWidth
// >= 3 applies the same nodata-aware box mean as
// fusion::raster::SmoothNodataAwareBox(), so the grid equals the CPU path's.
// Every call returns false when CUDA is not compiled in, no device is
// present, or a CUDA call fails; the caller then builds the grid on the CPU.
class GpuChmBuilder {
public:
    GpuChmBuilder() = default;
    ~GpuChmBuilder();
    GpuChmBuilder(const GpuChmBuilder&) = delete;
    GpuChmBuilder& operator=(const GpuChmBuilder&) = delete;

    // Starts a grid of cols x rows cells, all nodata
    bool Begin(int cols, int rows);

    // Adds one batch of points; cellIndices and heights have the same length
    bool AddPoints(const std::vector<uint32_t>& cellIndices, const std::vector<float>& heights);

    // Finishes the grid (smoothing when smoothWidth >= 3) and copies it to outGrid
    bool Finish(float nodataValue, int smoothWidth, std::vector<float>& outGrid);

private:
    void* m_handle = nullptr;
    int m_cols = 0;
    int m_rows = 0;
};

} // namespace fusion::cuda

#endif // FUSION_CUDA_CANOPYMODEL_CUDA_H
