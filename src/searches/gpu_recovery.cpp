#include "searches/gpu_recovery.h"

#include "diagnostics/diagnostics_log.h"
#include "searches/search_runner.h"
#if FOREVERVALIDATOR_HAS_HIP
#include "searches/hip_calibration_limits.h"
#endif

#include <atomic>
#include <cstdlib>

#if FOREVERVALIDATOR_HAS_CUDA
#include <cuda_runtime_api.h>
#endif

namespace forevertas {

std::optional<std::string> GpuStickyError(PhysicsBackend backend) {
#if FOREVERVALIDATOR_HAS_CUDA
    if (backend == PhysicsBackend::Cuda) {
        // A sticky error (the context lost) comes back from every call; a
        // passing one (out of memory) is only left over: cleared first.
        static_cast<void>(cudaGetLastError());
        cudaError_t error = cudaDeviceSynchronize();
        if (error == cudaSuccess) error = cudaGetLastError();
        if (error == cudaSuccess) return std::nullopt;
        return std::string(cudaGetErrorName(error)) + ": " + cudaGetErrorString(error);
    }
#endif
#if FOREVERVALIDATOR_HAS_HIP
    if (backend == PhysicsBackend::Hip) return HipStickyError();
#endif
    static_cast<void>(backend);
    return std::nullopt;
}

std::optional<std::string> EnvironmentValue(const char *name) {
#if defined(_WIN32)
    char *value = nullptr;
    std::size_t size = 0u;
    if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) return std::nullopt;
    std::string text(value);
    std::free(value);
    return text;
#else
    const char *value = std::getenv(name);
    if (value == nullptr) return std::nullopt;
    return std::string(value);
#endif
}

void ClearPassingGpuError(PhysicsBackend backend) {
#if FOREVERVALIDATOR_HAS_CUDA
    if (backend == PhysicsBackend::Cuda) static_cast<void>(cudaGetLastError());
#endif
#if FOREVERVALIDATOR_HAS_HIP
    if (backend == PhysicsBackend::Hip) ClearHipError();
#endif
    static_cast<void>(backend);
}

void InjectGpuFaultOnce(PhysicsBackend backend) {
    static std::atomic_bool done{false};
    if (!EnvironmentValue("FOREVERTAS_GPU_FAULT") || done.exchange(true)) return;
#if FOREVERVALIDATOR_HAS_CUDA && defined(CUDART_VERSION) && CUDART_VERSION >= 12000
    if (backend != PhysicsBackend::Cuda) return;
    static const char kPtx[] =
            ".version 7.0\n.target sm_50\n.address_size 64\n"
            ".visible .entry fault()\n{\n.reg .u64 %rd<2>;\n.reg .u32 %r<2>;\n"
            "mov.u64 %rd1, 0;\nmov.u32 %r1, 1;\nst.global.u32 [%rd1], %r1;\nret;\n}\n";
    cudaLibrary_t library = nullptr;
    cudaKernel_t kernel = nullptr;
    if (cudaLibraryLoadData(&library, kPtx, nullptr, nullptr, 0u, nullptr, nullptr, 0u) != cudaSuccess ||
        cudaLibraryGetKernel(&kernel, library, "fault") != cudaSuccess) {
        diagnostics::Log("gpu: test fault kernel unavailable");
        return;
    }
    cudaLaunchKernel(reinterpret_cast<const void *>(kernel), dim3(1u), dim3(1u), nullptr, 0u, nullptr);
    diagnostics::Log("gpu: test fault kernel launched (%s)", cudaGetErrorName(cudaDeviceSynchronize()));
#else
    static_cast<void>(backend);
#endif
}

}  // namespace forevertas
