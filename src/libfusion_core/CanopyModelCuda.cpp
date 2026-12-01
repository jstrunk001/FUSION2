// CanopyModelCuda.cpp : Host wrapper for building a canopy height model on the GPU
//
#include "fusion/cuda/CanopyModelCuda.h"

#if defined(FUSION_HAS_CUDA)
extern "C" bool FusionCudaDeviceAvailable();
extern "C" void* CudaChmBegin(int cols, int rows);
extern "C" bool CudaChmAddPoints(void* handle, const uint32_t* cellIndices, const float* heights, int64_t numPoints);
extern "C" bool CudaChmFinish(void* handle, float nodataValue, int smoothWidth, float* h_outGrid);
extern "C" void CudaChmEnd(void* handle);
#endif

namespace fusion::cuda {

bool IsCudaAvailable() {
#if defined(FUSION_HAS_CUDA)
    return FusionCudaDeviceAvailable();
#else
    return false;
#endif
}

GpuChmBuilder::~GpuChmBuilder() {
#if defined(FUSION_HAS_CUDA)
    CudaChmEnd(m_handle);
#endif
}

bool GpuChmBuilder::Begin(int cols, int rows) {
    // 1. the grid must have cells, and every cell index must fit in 32 bits
    if (cols <= 0 || rows <= 0 || static_cast<uint64_t>(cols) * static_cast<uint64_t>(rows) > UINT32_MAX) {
        return false;
    }
    m_cols = cols;
    m_rows = rows;

    // 2. allocate the device grid
#if defined(FUSION_HAS_CUDA)
    CudaChmEnd(m_handle);
    m_handle = CudaChmBegin(cols, rows);
    return m_handle != nullptr;
#else
    return false;
#endif
}

bool GpuChmBuilder::AddPoints(const std::vector<uint32_t>& cellIndices, const std::vector<float>& heights) {
    if (m_handle == nullptr || cellIndices.size() != heights.size()) {
        return false;
    }
#if defined(FUSION_HAS_CUDA)
    return CudaChmAddPoints(m_handle, cellIndices.data(), heights.data(), static_cast<int64_t>(heights.size()));
#else
    return false;
#endif
}

bool GpuChmBuilder::Finish(float nodataValue, int smoothWidth, std::vector<float>& outGrid) {
    if (m_handle == nullptr) {
        return false;
    }
    outGrid.assign(static_cast<size_t>(m_cols) * m_rows, nodataValue);
#if defined(FUSION_HAS_CUDA)
    return CudaChmFinish(m_handle, nodataValue, smoothWidth, outGrid.data());
#else
    return false;
#endif
}

} // namespace fusion::cuda
