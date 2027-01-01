#include "compute/compute_local.h"
#include "compute/gpu_restart_state.h"
#include "diagnostics/diagnostics_log.h"
#include "searches/gpu_recovery.h"
#include "searches/search_algorithm.h"

#include <array>
#include <atomic>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

// Compile the real module wrapper against these stubs only. No driver,
// device probe, GPU fault injection, real parser or sandbox is linked in.
namespace {
using forevertas::PhysicsBackend;
using forevertas::compute::SearchOutcome;
thread_local bool sticky = false;
std::array<unsigned, 5> observed{};
std::array<unsigned, 5> probed{};
}

namespace forevertas {
OptionConfiguration DefaultSearchAlgorithmConfiguration() { return {}; }
std::vector<OptionConfiguration> DefaultModifierConfigurations() { return {}; }
OptionConfiguration DefaultEvaluationTargetConfiguration() { return {}; }
SearchResult RunSearch(const SearchRequest &request, const SearchRunControl *) {
    ++observed[static_cast<unsigned>(request.backend)];
    sticky = false;
    if (request.replayPath == "fake passing failure") throw std::runtime_error("passing fixture failure");
    if (request.replayPath == "fake sticky failure") {
        sticky = true;
        throw std::runtime_error("first fixture reason");
    }
    if (request.replayPath == "fake driver reset") throw std::runtime_error(kGpuDriverReset);
    if (request.replayPath == "cancel") throw SearchCancelled();
    throw NoEligibleEvaluation();
}
std::optional<std::string> GpuStickyError(PhysicsBackend backend) {
    ++probed[static_cast<unsigned>(backend)];
    return sticky ? std::optional<std::string>{"synthetic restart reason"} : std::nullopt;
}
void InjectGpuFaultOnce(PhysicsBackend) {} // Explicitly inert in this mock-only target.
}
namespace forevertas::diagnostics { void Log(const char *, ...) noexcept {} }
namespace forevervalidator { void UseStrongestHipDevice() noexcept {} }
namespace forevervalidator::experimental {
PhysicsSandboxState::PhysicsSandboxState(PhysicsSandboxState &&) noexcept = default;
PhysicsSandboxState &PhysicsSandboxState::operator=(PhysicsSandboxState &&) noexcept = default;
PhysicsSandboxState::~PhysicsSandboxState() = default;
}

int main() {
    using namespace forevertas;
    bool okay = true;
    const auto check = [&](bool pass, const char *why) {
        if (!pass) std::cerr << why << '\n';
        okay &= pass;
    };
    const auto run = [](PhysicsBackend backend, const char *fixture) {
        SearchRequest request{"mock install", fixture};
        request.backend = backend;
        SearchOutcome result;
        compute::LocalRunSearch(request, nullptr, &result);
        return result;
    };
    const auto restarted = [](const SearchOutcome &out) {
        return out.kind == SearchOutcome::Kind::Failed &&
                out.message.find(kGpuNeedsRestart) == 0;
    };
    check(run(PhysicsBackend::Cuda, "cancel").kind == SearchOutcome::Kind::Cancelled,
          "cancellation became a device failure");
    const auto passing = run(PhysicsBackend::Cuda, "fake passing failure");
    check(passing.kind == SearchOutcome::Kind::Failed && passing.message == "passing fixture failure" &&
          run(PhysicsBackend::Cuda, "none").kind == SearchOutcome::Kind::NoEligibleEvaluation,
          "a transient failure disabled its backend");
    const auto poison = run(PhysicsBackend::Cuda, "fake sticky failure");
    check(restarted(poison) && poison.message.find("first fixture reason") != std::string::npos,
          "failure lost the original diagnostic or restart guidance");
    const auto blocked = run(PhysicsBackend::Cuda, "none");
    check(restarted(blocked) && observed[static_cast<unsigned>(PhysicsBackend::Cuda)] == 4u,
          "searched again on the GPU that a search had poisoned");
    forevertas::compute::GpuStatus status;
    compute::LocalStatus(PhysicsBackend::Cuda, &status);
    check(!status.ready && status.diagnostic.find(kGpuNeedsRestart) == 0,
          "device availability did not reflect the restart requirement");
    check(run(PhysicsBackend::OptimizedCpu, "none").kind == SearchOutcome::Kind::NoEligibleEvaluation,
          "CUDA restart blocked CPU");
    check(run(PhysicsBackend::Hip, "none").kind == SearchOutcome::Kind::NoEligibleEvaluation,
          "CUDA restart blocked unrelated HIP");
    check(restarted(run(PhysicsBackend::Hip, "fake driver reset")),
          "driver reset did not quarantine the affected backend");
    check(run(PhysicsBackend::MultiThreadedCpu, "fake passing failure").message == "passing fixture failure" &&
          probed[static_cast<unsigned>(PhysicsBackend::MultiThreadedCpu)] == 0u,
          "a CPU-only failure consulted the GPU's error state");
    compute::GpuRestartState concurrent;
    const auto first = std::string(kGpuNeedsRestart) + " (first)";
    const auto next = std::string(kGpuNeedsRestart) + " (further resets)";
    concurrent.Record(PhysicsBackend::Cuda, first);
    concurrent.Record(PhysicsBackend::OptimizedCpu, next);
    concurrent.Record(PhysicsBackend::Hip, "recoverable runtime message");
    check(!concurrent.Failure(PhysicsBackend::Hip) && !concurrent.Failure(PhysicsBackend::OptimizedCpu),
          "a non-sticky error or CPU route was quarantined");
    std::atomic<bool> isolated{true};
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < 8u; ++i) {
        const auto backend = (i & 1u) != 0u ? PhysicsBackend::Hip : PhysicsBackend::Cuda;
        threads.emplace_back([&, backend] {
            for (unsigned j = 0; j < 256u; ++j) {
                concurrent.Record(backend, next);
                if (concurrent.Failure(PhysicsBackend::Cuda) != first ||
                    concurrent.Failure(PhysicsBackend::Reference).has_value())
                    isolated.store(false, std::memory_order_relaxed);
            }
        });
    }
    for (auto &thread : threads) thread.join();
    check(isolated.load(std::memory_order_relaxed) && concurrent.Failure(PhysicsBackend::Hip) == next,
          "parallel workers replaced a backend's first restart reason or touched CPU");
    if (okay) std::cout << "Mock-only GPU restart: per-backend poison, diagnostics, recoverable failure, unaffected CPU\n";
    return okay ? 0 : 1;
}
