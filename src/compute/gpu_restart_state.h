#ifndef FOREVERTAS_COMPUTE_GPU_RESTART_STATE_H
#define FOREVERTAS_COMPUTE_GPU_RESTART_STATE_H

#include "physics_backend.h"
#include "searches/gpu_recovery.h"

#include <array>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace forevertas::compute {

inline bool IsGpuRestartDiagnostic(std::string_view message) {
    return message.substr(0, sizeof(kGpuNeedsRestart) - 1) == kGpuNeedsRestart;
}

// A poisoned device context does not recover by retrying a search. Keep the
// *first* restart reason per device backend; concurrent searches may see the
// same failure. CPU and the other vendor's GPU remain independent.
class GpuRestartState final {
public:
    std::optional<std::string> Failure(PhysicsBackend backend) const {
        if (!IsGpuBackend(backend)) return std::nullopt;
        const std::lock_guard<std::mutex> lock{mutex_};
        return failures_[Slot(backend)];
    }

    void Record(PhysicsBackend backend, std::string message) {
        if (!IsGpuBackend(backend) || !IsGpuRestartDiagnostic(message)) return;
        const std::lock_guard<std::mutex> lock{mutex_};
        auto &first = failures_[Slot(backend)];
        if (!first) first.emplace(std::move(message));
    }

private:
    static std::size_t Slot(PhysicsBackend backend) noexcept {
        return backend == PhysicsBackend::Cuda ? 0u : 1u;
    }
    mutable std::mutex mutex_;
    std::array<std::optional<std::string>, 2> failures_{};
};

}  // namespace forevertas::compute

#endif
