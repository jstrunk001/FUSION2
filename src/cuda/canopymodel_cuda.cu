// canopymodel_cuda.cu : per-cell maximum height and smoothing on the GPU for canopymodel /gpu
//
// The CPU computes each point's grid cell and canopy height with the same
// code as the CPU path (ground lookup, /slope, /zmult, /zshift), then hands
// batches of (cell, height) pairs to the GPU. The GPU keeps the largest
// height per cell and, with /smooth, applies the same nodata-aware box mean
// as fusion::raster::SmoothNodataAwareBox(), summing in double precision in
// the same order, so the result equals the CPU path's.
//
#include <cuda_runtime.h>
#include <device_launch_parameters.h>

#include <climits>
#include <cstddef>
#include <cstdint>

namespace {

constexpr int kEmptyCellKey = INT_MIN;  // a cell no point has reached yet
constexpr int kThreadsPerBlock = 256;

// Maps a float to an int whose signed order matches the float order, for
// negative heights as well as positive ones, so atomicMax on the int keeps
// the largest float. Positive floats already order like ints; negative
// floats have their magnitude bits flipped. NaN never reaches the GPU.
__device__ __forceinline__ int FloatToOrderedInt(float value) {
    int bits = __float_as_int(value);
    return (bits >= 0) ? bits : (bits ^ 0x7FFFFFFF);
}

__device__ __forceinline__ float OrderedIntToFloat(int key) {
    int bits = (key >= 0) ? key : (key ^ 0x7FFFFFFF);
    return __int_as_float(bits);
}

// Kernel: mark every cell as not yet reached
__global__ void InitCellKeysKernel(int* cellKeys, int64_t numCells) {
    int64_t idx = static_cast<int64_t>(blockIdx.x) * blockDim.x + threadIdx.x;
    if (idx < numCells) {
        cellKeys[idx] = kEmptyCellKey;
    }
}

// Kernel: keep the largest height per cell
__global__ void MaxHeightPerCellKernel(const uint32_t* cellIndices, const float* heights, int64_t numPoints, int* cellKeys) {
    int64_t idx = static_cast<int64_t>(blockIdx.x) * blockDim.x + threadIdx.x;
    if (idx < numPoints) {
        atomicMax(&cellKeys[cellIndices[idx]], FloatToOrderedInt(heights[idx]));
    }
}

// Kernel: convert the per-cell keys back to heights, with nodata for cells no point reached
__global__ void KeysToHeightsKernel(const int* cellKeys, int64_t numCells, float nodataValue, float* heights) {
    int64_t idx = static_cast<int64_t>(blockIdx.x) * blockDim.x + threadIdx.x;
    if (idx < numCells) {
        int key = cellKeys[idx];
        heights[idx] = (key == kEmptyCellKey) ? nodataValue : OrderedIntToFloat(key);
    }
}

// Kernel: horizontal pass of the nodata-aware box mean (sum and count of valid cells in the row window)
__global__ void SmoothHorizontalKernel(const float* grid, int cols, int rows, int halfWindow, float nodataValue,
                                       double* horizSum, int* horizCount) {
    int64_t idx = static_cast<int64_t>(blockIdx.x) * blockDim.x + threadIdx.x;
    if (idx >= static_cast<int64_t>(cols) * rows) {
        return;
    }
    int r = static_cast<int>(idx / cols);
    int c = static_cast<int>(idx % cols);
    int cLo = (c - halfWindow > 0) ? (c - halfWindow) : 0;
    int cHi = (c + halfWindow < cols - 1) ? (c + halfWindow) : (cols - 1);
    double sum = 0.0;
    int count = 0;
    for (int nc = cLo; nc <= cHi; ++nc) {
        float value = grid[static_cast<int64_t>(r) * cols + nc];
        if (value != nodataValue) {
            sum += value;
            count++;
        }
    }
    horizSum[idx] = sum;
    horizCount[idx] = count;
}

// Kernel: vertical pass, finishing the box mean; nodata cells stay nodata
__global__ void SmoothVerticalKernel(const float* grid, const double* horizSum, const int* horizCount,
                                     int cols, int rows, int halfWindow, float nodataValue, float* smoothed) {
    int64_t idx = static_cast<int64_t>(blockIdx.x) * blockDim.x + threadIdx.x;
    if (idx >= static_cast<int64_t>(cols) * rows) {
        return;
    }
    float value = grid[idx];
    smoothed[idx] = value;
    if (value == nodataValue) {
        return;
    }
    int r = static_cast<int>(idx / cols);
    int c = static_cast<int>(idx % cols);
    int rLo = (r - halfWindow > 0) ? (r - halfWindow) : 0;
    int rHi = (r + halfWindow < rows - 1) ? (r + halfWindow) : (rows - 1);
    double sum = 0.0;
    int count = 0;
    for (int nr = rLo; nr <= rHi; ++nr) {
        int64_t neighborIdx = static_cast<int64_t>(nr) * cols + c;
        sum += horizSum[neighborIdx];
        count += horizCount[neighborIdx];
    }
    if (count > 0) {
        smoothed[idx] = static_cast<float>(sum / count);
    }
}

unsigned int BlocksFor(int64_t numItems) {
    return static_cast<unsigned int>((numItems + kThreadsPerBlock - 1) / kThreadsPerBlock);
}

// Device state kept between calls while one canopy height model is built
struct ChmBuild {
    int cols = 0;
    int rows = 0;
    int64_t numCells = 0;
    int* d_cellKeys = nullptr;
    uint32_t* d_batchCells = nullptr;
    float* d_batchHeights = nullptr;
    int64_t batchCapacity = 0;
};

} // namespace

// Report whether at least one CUDA device and driver are present at runtime
extern "C" bool FusionCudaDeviceAvailable() {
    int deviceCount = 0;
    if (cudaGetDeviceCount(&deviceCount) != cudaSuccess) {
        return false;
    }
    return deviceCount > 0;
}

// Starts a canopy height model of cols x rows cells on the device; returns
// nullptr when the device memory cannot be allocated
extern "C" void* CudaChmBegin(int cols, int rows) {
    ChmBuild* build = new ChmBuild();
    build->cols = cols;
    build->rows = rows;
    build->numCells = static_cast<int64_t>(cols) * rows;
    bool isOk = cudaMalloc(&build->d_cellKeys, build->numCells * sizeof(int)) == cudaSuccess;
    if (isOk) {
        InitCellKeysKernel<<<BlocksFor(build->numCells), kThreadsPerBlock>>>(build->d_cellKeys, build->numCells);
        isOk = cudaGetLastError() == cudaSuccess;
    }
    if (!isOk) {
        cudaFree(build->d_cellKeys);
        delete build;
        return nullptr;
    }
    return build;
}

// Adds one batch of points: cellIndices[i] is the cell of point i and heights[i] its height
extern "C" bool CudaChmAddPoints(void* handle, const uint32_t* cellIndices, const float* heights, int64_t numPoints) {
    ChmBuild* build = static_cast<ChmBuild*>(handle);
    if (build == nullptr) {
        return false;
    }
    if (numPoints <= 0) {
        return true;
    }

    // 1. grow the batch buffers when this batch is larger than any before
    if (numPoints > build->batchCapacity) {
        cudaFree(build->d_batchCells);
        cudaFree(build->d_batchHeights);
        build->d_batchCells = nullptr;
        build->d_batchHeights = nullptr;
        build->batchCapacity = 0;
        if (cudaMalloc(&build->d_batchCells, numPoints * sizeof(uint32_t)) != cudaSuccess ||
            cudaMalloc(&build->d_batchHeights, numPoints * sizeof(float)) != cudaSuccess) {
            return false;
        }
        build->batchCapacity = numPoints;
    }

    // 2. copy the batch to the device and keep the largest height per cell
    if (cudaMemcpy(build->d_batchCells, cellIndices, numPoints * sizeof(uint32_t), cudaMemcpyHostToDevice) != cudaSuccess ||
        cudaMemcpy(build->d_batchHeights, heights, numPoints * sizeof(float), cudaMemcpyHostToDevice) != cudaSuccess) {
        return false;
    }
    MaxHeightPerCellKernel<<<BlocksFor(numPoints), kThreadsPerBlock>>>(build->d_batchCells, build->d_batchHeights, numPoints, build->d_cellKeys);
    return cudaGetLastError() == cudaSuccess;
}

// Finishes the model: converts to heights (nodata where no point landed),
// smooths when smoothWidth >= 3, and copies the grid to h_outGrid
// (cols * rows floats)
extern "C" bool CudaChmFinish(void* handle, float nodataValue, int smoothWidth, float* h_outGrid) {
    ChmBuild* build = static_cast<ChmBuild*>(handle);
    if (build == nullptr) {
        return false;
    }

    // 1. per-cell keys to heights
    float* d_heights = nullptr;
    bool isOk = cudaMalloc(&d_heights, build->numCells * sizeof(float)) == cudaSuccess;
    if (isOk) {
        KeysToHeightsKernel<<<BlocksFor(build->numCells), kThreadsPerBlock>>>(build->d_cellKeys, build->numCells, nodataValue, d_heights);
        isOk = cudaGetLastError() == cudaSuccess;
    }

    // 2. optional nodata-aware box smoothing, window bumped to the next odd size as on the CPU
    float* d_result = d_heights;
    float* d_smoothed = nullptr;
    double* d_horizSum = nullptr;
    int* d_horizCount = nullptr;
    if (isOk && smoothWidth >= 3) {
        if (smoothWidth % 2 == 0) {
            smoothWidth += 1;
        }
        int halfWindow = smoothWidth / 2;
        isOk = cudaMalloc(&d_smoothed, build->numCells * sizeof(float)) == cudaSuccess &&
            cudaMalloc(&d_horizSum, build->numCells * sizeof(double)) == cudaSuccess &&
            cudaMalloc(&d_horizCount, build->numCells * sizeof(int)) == cudaSuccess;
        if (isOk) {
            SmoothHorizontalKernel<<<BlocksFor(build->numCells), kThreadsPerBlock>>>(
                d_heights, build->cols, build->rows, halfWindow, nodataValue, d_horizSum, d_horizCount);
            SmoothVerticalKernel<<<BlocksFor(build->numCells), kThreadsPerBlock>>>(
                d_heights, d_horizSum, d_horizCount, build->cols, build->rows, halfWindow, nodataValue, d_smoothed);
            isOk = cudaGetLastError() == cudaSuccess;
            d_result = d_smoothed;
        }
    }

    // 3. copy the finished grid to the host
    if (isOk) {
        isOk = cudaMemcpy(h_outGrid, d_result, build->numCells * sizeof(float), cudaMemcpyDeviceToHost) == cudaSuccess;
    }

    cudaFree(d_heights);
    cudaFree(d_smoothed);
    cudaFree(d_horizSum);
    cudaFree(d_horizCount);
    return isOk;
}

// Releases the device memory of a model started with CudaChmBegin()
extern "C" void CudaChmEnd(void* handle) {
    ChmBuild* build = static_cast<ChmBuild*>(handle);
    if (build == nullptr) {
        return;
    }
    cudaFree(build->d_cellKeys);
    cudaFree(build->d_batchCells);
    cudaFree(build->d_batchHeights);
    delete build;
}
