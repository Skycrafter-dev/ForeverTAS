#include "searches/hip_calibration_limits.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>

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

namespace {

// The card's own count of its free memory (Linux amdgpu, by the card's PCI
// bus id). HIP's leaves out what graphics hold (the desktop, In-game, a
// browser): batches calibrated on it alone overfilled the card, which then
// searched many times slower.
std::optional<std::uint64_t> CardFreeMemoryBytes(int device) {
    char busId[32] = {};
    if (hipDeviceGetPCIBusId(busId, static_cast<int>(sizeof(busId)), device) != hipSuccess) {
        return std::nullopt;
    }
    std::string folder = std::string("/sys/bus/pci/devices/") + busId + "/";
    for (char &c : folder) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const auto read = [&folder](const char *name) -> std::optional<std::uint64_t> {
        std::ifstream file(folder + name);
        std::uint64_t value = 0;
        if (!(file >> value)) return std::nullopt;
        return value;
    };
    const auto total = read("mem_info_vram_total");
    const auto used = read("mem_info_vram_used");
    if (!total || !used || *used > *total) return std::nullopt;
    return *total - *used;
}

}  // namespace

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
    if (const auto card = CardFreeMemoryBytes(device)) {
        freeMemory = static_cast<std::size_t>(std::min<std::uint64_t>(freeMemory, *card));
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
