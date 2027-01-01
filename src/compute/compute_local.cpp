#include "compute/compute_local.h"
#include "compute/gpu_restart_state.h"
#include "diagnostics/diagnostics_log.h"
#include "searches/gpu_recovery.h"

#include "searches/search_algorithm.h"

#include <forevervalidator/validation.h>

#include <exception>

namespace forevertas::compute {
namespace {

#if FOREVERVALIDATOR_HAS_CUDA
[[maybe_unused]] constexpr bool kCuda = true;
#else
[[maybe_unused]] constexpr bool kCuda = false;
#endif
#if FOREVERVALIDATOR_HAS_HIP
[[maybe_unused]] constexpr bool kHip = true;
#else
[[maybe_unused]] constexpr bool kHip = false;
#endif

GpuRestartState restartState;

}  // namespace

bool LocalHas(PhysicsBackend backend) noexcept {
    switch (backend) {
    case PhysicsBackend::Cuda:
        return kCuda;
    case PhysicsBackend::Hip:
        return kHip;
    default:
        return true;
    }
}

void LocalStatus(PhysicsBackend backend, GpuStatus *out) {
    *out = {};
    if (const auto failed = restartState.Failure(backend)) {
        out->diagnostic = *failed;
        return;
    }
#if FOREVERVALIDATOR_HAS_CUDA
    if (backend == PhysicsBackend::Cuda) {
        const forevervalidator::CudaBackendDiagnostics cuda =
                forevervalidator::QueryCudaBackendDiagnostics();
        out->ready = cuda.IsReady();
        out->deviceName = cuda.deviceName;
        out->computeMajor = cuda.computeCapabilityMajor;
        out->computeMinor = cuda.computeCapabilityMinor;
        out->diagnostic = cuda.diagnostic;
        return;
    }
#endif
#if FOREVERVALIDATOR_HAS_HIP
    if (backend == PhysicsBackend::Hip) {
        forevervalidator::UseStrongestHipDevice();
        const forevervalidator::HipBackendDiagnostics hip =
                forevervalidator::QueryHipBackendDiagnostics();
        out->ready = hip.IsReady();
        out->deviceName = hip.deviceName;
        out->diagnostic = hip.diagnostic;
        return;
    }
#endif
    static_cast<void>(backend);
    out->diagnostic = "not built in";
}

void LocalRunSearch(const SearchRequest &request, const SearchRunControl *control,
                    SearchOutcome *out) {
    *out = {};
    try {
        if (const auto failed = restartState.Failure(request.backend))
            throw std::runtime_error(*failed);
        InjectGpuFaultOnce(request.backend);
        // HIP works on the calling thread's card: the strongest, not HIP's first
        if (request.backend == PhysicsBackend::Hip) forevervalidator::UseStrongestHipDevice();
        try {
            out->result.emplace(RunSearch(request, control));
        } catch (const SearchCancelled &) {
            throw;
        } catch (const NoEligibleEvaluation &) {
            throw;
        } catch (const std::exception &error) {
            if (!IsGpuBackend(request.backend)) throw;
            auto unusable = GpuStickyError(request.backend);
            if (!unusable && std::string_view(error.what()).find(kGpuDriverReset) != std::string_view::npos)
                unusable = "the driver reset the card";
            if (!unusable) throw;
            const auto message = std::string(kGpuNeedsRestart) + " (" + *unusable + "; " + error.what() + ")";
            restartState.Record(request.backend, message);
            diagnostics::Log("gpu: %s", message.c_str());
            throw std::runtime_error(message);
        }
        out->kind = SearchOutcome::Kind::Done;
    } catch (const NoEligibleEvaluation &error) {
        out->kind = SearchOutcome::Kind::NoEligibleEvaluation;
        out->attemptWindow = error.attemptWindow;
        out->message = error.what();
    } catch (const SearchCancelled &) {
        out->kind = SearchOutcome::Kind::Cancelled;
    } catch (const std::exception &error) {
        out->kind = SearchOutcome::Kind::Failed;
        out->message = error.what();
    } catch (...) {
        out->kind = SearchOutcome::Kind::Failed;
        out->message = "unknown failure in the GPU module";
    }
}

}  // namespace forevertas::compute
