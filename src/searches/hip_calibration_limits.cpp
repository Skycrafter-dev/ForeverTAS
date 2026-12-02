#include "searches/hip_calibration_limits.h"

#include <stdexcept>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmacro-redefined"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#pragma clang diagnostic ignored "-Wsign-compare"
#pragma clang diagnostic ignored "-Wunused-parameter"
#endif
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#include <hip/hip_runtime_api.h>
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace forevertas {

void ClearHipError() { static_cast<void>(hipGetLastError()); }

std::optional<std::string> HipStickyError() {
    // (a passing error, out of memory, is only left over: cleared first)
    static_cast<void>(hipGetLastError());
    hipError_t error = hipDeviceSynchronize();
    if (error == hipSuccess) error = hipGetLastError();
    if (error == hipSuccess) return std::nullopt;
    return std::string(hipGetErrorName(error)) + ": " + hipGetErrorString(error);
}

CudaCalibrationDeviceLimits QueryHipCalibrationDeviceLimits() {
    int device = 0;
    hipDeviceProp_t properties{};
    std::size_t freeMemory = 0u;
    std::size_t totalMemory = 0u;
    hipError_t error = hipGetDevice(&device);
    if (error == hipSuccess) {
        error = hipGetDeviceProperties(&properties, device);
    }
    if (error == hipSuccess) {
        error = hipMemGetInfo(&freeMemory, &totalMemory);
    }
    if (error != hipSuccess) {
        throw std::runtime_error(
                std::string("querying HIP calibration safety limits failed: ") +
                hipGetErrorString(error));
    }
    CudaCalibrationDeviceLimits limits;
    limits.totalMemoryBytes = totalMemory;
    limits.freeMemoryBytes = freeMemory;
    limits.kernelWatchdog = properties.kernelExecTimeoutEnabled != 0;
    limits.maximumThreadsPerBlock = properties.maxThreadsPerBlock;
    limits.maximumGridDimensionX = properties.maxGridSize[0];
    limits.registersPerBlock = properties.regsPerBlock;
    limits.registersPerMultiprocessor = properties.regsPerMultiprocessor;
    limits.maximumThreadsPerMultiprocessor =
            properties.maxThreadsPerMultiProcessor;
    limits.maximumBlocksPerMultiprocessor =
            properties.maxBlocksPerMultiProcessor;
    limits.multiprocessorCount = properties.multiProcessorCount;
    // CUDA's occupancy model (registers, blocks and threads per multiprocessor)
    // does not hold on AMD, which counts them per SIMD and wave: an RX 7600 XT
    // had valid launches refused. HIP rejects an invalid launch itself.
    limits.requireCudaExecutionLimits = false;
    return limits;
}

}  // namespace forevertas
