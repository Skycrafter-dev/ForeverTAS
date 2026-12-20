#include "searches/idle_lease_cache.h"
#include "searches/search_runner.h"
#include "searches/loaded_maps.h"
#include "diagnostics/diagnostics_log.h"

#include "input_timeline_time.h"
#include "mutations/composite_input_mutator.h"
#include "mutations/input_event_utils.h"
#include "replay_file_io.h"
#include "searches/algorithm_registry.h"
#include "searches/cuda_search_configuration.h"
#include "searches/option_settings_utils.h"
#include "searches/pack_files.h"
#include "searches/tree_search.h"

#include <forevervalidator/experimental/physics_sandbox.h>
#include <forevervalidator/native.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <future>
#include <limits>
#include <map>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#include <tuple>
#include <utility>

namespace forevertas {
namespace {

// Approximate physics on the multi-threaded CPU backend: every worker but one
// runs the twin, the last rebuilds each new best on exact physics. 0 when the
// twin runs on the GPU (or the search is exact).
std::uint32_t ApproximateCpuThreads(const SearchRequest &request) {
    return request.approximatePhysics &&
                    request.backend == PhysicsBackend::MultiThreadedCpu &&
                    request.parallelSampleCount >= 2u
            ? request.parallelSampleCount - 1u
            : 0u;
}

// The twin's batch on CPU threads: a quarter second's work or so.
std::uint32_t ApproximateCpuBatchSize(std::uint32_t threads) {
    return std::max(1024u, 512u * threads);
}

using forevervalidator::DiscriminatedResult;

template<typename T, typename Error>
T Require(DiscriminatedResult<T, Error> result, const char *operation) {
    if (!result) {
        std::string message = std::string(operation) + " failed";
        if (!result.Error().diagnostic.empty()) {
            message += ": " + result.Error().diagnostic;
        }
        throw std::runtime_error(std::move(message));
    }
    return std::move(result).Value();
}

void CheckCancellation(const SearchRunControl *control) {
    if (control != nullptr && control->cancellationRequested &&
        control->cancellationRequested()) {
        throw SearchCancelled();
    }
}

void ReportProgress(const SearchRunControl *control,
                    SearchProgressStage stage,
                    std::uint64_t completedWork,
                    std::uint64_t totalWork) {
    if (control != nullptr && control->progressChanged) {
        control->progressChanged(
                {stage, completedWork, totalWork});
    }
}

forevervalidator::experimental::PhysicsSandboxOptions CanonicalOptions(
        const SearchRequest &request,
        forevervalidator::SimulationBackend backend) {
    forevervalidator::experimental::PhysicsSandboxOptions options;
    options.backend = backend;
    options.tickDurationMs = kSearchTickDurationMs;
    options.timelineMode = forevervalidator::experimental::
            PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = request.simulationHorizonMs;
    options.validationSeed = request.validationSeed;
    // the Distance target measures where the game looked for contacts
    options.recordContactChecks = request.evaluationTarget.id == kDistanceTargetEvaluationId;
    return options;
}

SearchTimelineFrame ToTimelineFrame(
        const forevervalidator::experimental::PhysicsSandboxStateView &view) {
    SearchTimelineFrame frame{
            static_cast<std::int64_t>(view.timeMs),
            view.car.position.x,
            view.car.position.y,
            view.car.position.z,
            view.car.rotationX,
            view.car.rotationY,
            view.car.rotationZ,
            view.car.rotationW,
            view.accelerate,
            view.brake,
            view.steering,
            view.checkpointsCollected,
            view.checkpointsTotal,
            view.completedLaps,
            view.totalLaps,
            view.raceCompleted,
            view.finishTimeMs,
            view.car.linearSpeed.x,
            view.car.linearSpeed.y,
            view.car.linearSpeed.z,
            view.car.signedSpeed,
            view.car.turbo,
            view.car.cameraFlightTransition,
            view.car.burning,
            view.car.gearChanged,
            view.car.wheelContact,
            view.car.wheelHasSurface,
            view.car.cameraSupportUp.x,
            view.car.cameraSupportUp.y,
            view.car.cameraSupportUp.z,
            view.stuntsScore};
    return frame;
}

struct TimelineSamplingRuntime {
    forevervalidator::experimental::PhysicsSandbox sandbox;
    forevervalidator::experimental::PhysicsSandboxState initialState;
    std::uint64_t finalTickCount = 0u;
};

TimelineSamplingRuntime CreateTimelineSamplingRuntime(
        const SearchRequest &request,
        const forevervalidator::AssetBytes &replay,
        const forevervalidator::ReplayIdentity &identity) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;

    AssetSource source = Require(
            OpenSearchPacks(request.packDirectory),
            "opening pack directory for timeline sampling");
    PhysicsSandboxOptions options = CanonicalOptions(
            request, ToForeverValidatorBackend(kAuxiliarySimulationBackend));
    PhysicsSandbox sandbox = Require(
            CreatePhysicsSandbox(std::move(source), options),
            "creating timeline-sampling sandbox");
    Require(sandbox.LoadScenario({replay.data(), replay.size()}, identity),
            "loading scenario for timeline sampling");
    PhysicsSandboxState initialState = Require(
            sandbox.CaptureState(),
            "capturing timeline-sampling initial state");
    return {
            std::move(sandbox),
            std::move(initialState),
            request.simulationHorizonMs / kSearchTickDurationMs};
}

TimelineSamplingRuntime CloneTimelineSamplingRuntime(
        const forevervalidator::experimental::PhysicsSandbox &source,
        std::uint64_t simulationHorizonMs) {
    using namespace forevervalidator::experimental;
    if (simulationHorizonMs % kSearchTickDurationMs != 0u) {
        throw std::runtime_error(
                "Simulation horizon is not aligned to the search tick duration");
    }
    PhysicsSandbox sandbox = Require(
            ClonePhysicsSandbox(source),
            "cloning timeline-sampling sandbox");
    PhysicsSandboxState initialState = Require(
            sandbox.CaptureState(),
            "capturing cloned timeline-sampling initial state");
    return {std::move(sandbox),
            std::move(initialState),
            simulationHorizonMs / kSearchTickDurationMs};
}

std::vector<SearchTimelineFrame> SampleTimeline(
        TimelineSamplingRuntime &runtime,
        const std::vector<
                forevervalidator::experimental::PhysicsSandboxInputEvent>
                &inputs,
        const SearchRunControl *control,
        bool reportProgress) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;

    CheckCancellation(control);
    PhysicsSandboxStateView state = Require(
            runtime.sandbox.RestoreState(runtime.initialState),
            "restoring timeline-sampling initial state");
    Require(runtime.sandbox.ReplaceInputs(inputs),
            "replacing inputs for timeline sampling");
    std::vector<SearchTimelineFrame> frames;
    if (runtime.finalTickCount >= frames.max_size()) {
        throw std::length_error("timeline contains too many ticks");
    }
    frames.reserve(
            static_cast<std::size_t>(runtime.finalTickCount) + 1u);
    frames.push_back(ToTimelineFrame(state));
    if (reportProgress) {
        ReportProgress(control,
                       SearchProgressStage::FinalSampling,
                       0u,
                       runtime.finalTickCount);
    }

    for (std::uint64_t tick = 1u;
         tick <= runtime.finalTickCount && !state.raceCompleted;
         ++tick) {
        CheckCancellation(control);
        state = Require(runtime.sandbox.AdvanceTicks(1u),
                        "sampling run timeline");
        frames.push_back(ToTimelineFrame(state));
        if (reportProgress &&
            (tick == runtime.finalTickCount || tick % 128u == 0u)) {
            ReportProgress(control,
                           SearchProgressStage::FinalSampling,
                           tick,
                           runtime.finalTickCount);
        }
    }
    return frames;
}

// kept (may be null): a runtime kept between calls for the same request
// (autorestart's restarts), loaded on first use instead of every time.
std::vector<SearchTimelineFrame> SampleBestTimeline(
        const SearchRequest &request,
        const forevervalidator::AssetBytes &replay,
        const forevervalidator::ReplayIdentity &identity,
        const std::vector<
                forevervalidator::experimental::PhysicsSandboxInputEvent>
                &inputs,
        const SearchRunControl *control,
        std::optional<TimelineSamplingRuntime> *kept) {
    ReportProgress(
            control, SearchProgressStage::FinalSamplingSetup, 0u, 0u);
    if (kept != nullptr) {
        if (!*kept) kept->emplace(CreateTimelineSamplingRuntime(request, replay, identity));
        return SampleTimeline(**kept, inputs, control, true);
    }
    TimelineSamplingRuntime runtime =
            CreateTimelineSamplingRuntime(request, replay, identity);
    return SampleTimeline(runtime, inputs, control, true);
}

class AsyncImprovementTimelineSampler final {
public:
    AsyncImprovementTimelineSampler(
            SearchRequest request,
            forevervalidator::AssetBytes replay,
            forevervalidator::ReplayIdentity identity,
            const SearchRunControl *control,
            std::function<void(const SearchLiveUpdate &)> callback,
            std::optional<TimelineSamplingRuntime> *kept)
        : request_(std::move(request)),
          replay_(std::move(replay)),
          identity_(std::move(identity)),
          control_(control),
          callback_(std::move(callback)),
          kept_(kept) {
        request_.backend = kAuxiliarySimulationBackend;
        samplingControl_.cancellationRequested = [this]() {
            return discardRequested_.load(std::memory_order_relaxed) ||
                    (control_ != nullptr &&
                     control_->cancellationRequested &&
                     control_->cancellationRequested());
        };
        worker_ = std::thread([this]() { Run(); });
    }

    ~AsyncImprovementTimelineSampler() {
        static_cast<void>(Stop(true));
    }

    AsyncImprovementTimelineSampler(
            const AsyncImprovementTimelineSampler &) = delete;
    AsyncImprovementTimelineSampler &operator=(
            const AsyncImprovementTimelineSampler &) = delete;

    void Submit(const SearchLiveUpdate &live) {
        std::exception_ptr failure;
        {
            std::lock_guard<std::mutex> guard(mutex_);
            failure = failure_;
            if (!failure && !stopRequested_) {
                if (live.winnerSource == SearchWinnerSource::Baseline ||
                    pending_.empty() ||
                    pending_.back().winnerSource ==
                            SearchWinnerSource::Baseline) {
                    pending_.push_back(live);
                } else {
                    pending_.back() = live;
                }
            }
        }
        if (failure) {
            std::rethrow_exception(failure);
        }
        ready_.notify_one();
    }

    std::exception_ptr Stop(bool discardPending) noexcept {
        if (discardPending) {
            discardRequested_.store(true, std::memory_order_relaxed);
        }
        {
            std::lock_guard<std::mutex> guard(mutex_);
            stopRequested_ = true;
            if (discardPending) {
                pending_.clear();
            }
        }
        ready_.notify_one();
        if (worker_.joinable()) {
            worker_.join();
        }
        std::lock_guard<std::mutex> guard(mutex_);
        return failure_;
    }

private:
    void Run() noexcept {
        try {
            std::optional<TimelineSamplingRuntime> own;
            std::optional<TimelineSamplingRuntime> &runtime = kept_ != nullptr ? *kept_ : own;
            // (the map loaded at once, as the winner worker's: not when the first best comes)
            try {
                if (!runtime) {
                    const auto started = std::chrono::steady_clock::now();
                    runtime.emplace(CreateTimelineSamplingRuntime(request_, replay_, identity_));
                    diagnostics::Log("search: the bests' frames on the CPU: map loaded in %lld ms",
                                     static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                             std::chrono::steady_clock::now() - started).count()));
                }
            } catch (...) {
            }
            for (;;) {
                std::optional<SearchLiveUpdate> task;
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    ready_.wait(lock, [this]() {
                        return stopRequested_ || !pending_.empty();
                    });
                    if (pending_.empty()) {
                        return;
                    }
                    task = std::move(pending_.front());
                    pending_.pop_front();
                }
                if (!runtime) {
                    runtime.emplace(CreateTimelineSamplingRuntime(
                            request_, replay_, identity_));
                }
                task->bestTimeline = SampleTimeline(
                        *runtime,
                        task->bestInputs,
                        &samplingControl_,
                        false);
                callback_(*task);
            }
        } catch (...) {
            std::lock_guard<std::mutex> guard(mutex_);
            failure_ = std::current_exception();
            pending_.clear();
            stopRequested_ = true;
        }
    }

    SearchRequest request_;
    forevervalidator::AssetBytes replay_;
    forevervalidator::ReplayIdentity identity_;
    const SearchRunControl *control_ = nullptr;
    SearchRunControl samplingControl_;
    std::function<void(const SearchLiveUpdate &)> callback_;
    std::atomic_bool discardRequested_{false};
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<SearchLiveUpdate> pending_;
    std::exception_ptr failure_;
    bool stopRequested_ = false;
    // (may be null) the runtime kept between restarts: this thread's alone
    // until Stop
    std::optional<TimelineSamplingRuntime> *kept_ = nullptr;
    std::thread worker_;
};

class OptimizedCpuWinnerWorker final {
public:
    // kept (may be null): a runtime kept between restarts, this worker's
    // alone while it lives
    OptimizedCpuWinnerWorker(
            SearchRequest request,
            forevervalidator::AssetBytes replay,
            forevervalidator::ReplayIdentity identity,
            std::optional<TimelineSamplingRuntime> *kept = nullptr)
        : request_(std::move(request)),
          replay_(std::move(replay)),
          identity_(std::move(identity)),
          kept_(kept) {
        request_.backend = kAuxiliarySimulationBackend;
        worker_ = std::thread([this]() { Run(); });
    }

    ~OptimizedCpuWinnerWorker() {
        {
            std::lock_guard<std::mutex> guard(mutex_);
            stopRequested_ = true;
        }
        ready_.notify_one();
        if (worker_.joinable()) {
            worker_.join();
        }
    }

    SearchExecutionContext::ResolvedCudaWinner Resolve(
            const std::vector<forevervalidator::experimental::
                                      PhysicsSandboxInputEvent> &inputs,
            std::int64_t evaluationStartTimeMs,
            std::uint32_t tick,
            const ConditionExecutionContext &context) {
        Task task;
        task.inputs = inputs;
        task.evaluationStartTimeMs = evaluationStartTimeMs;
        task.tick = tick;
        task.context = context;
        std::future<SearchExecutionContext::ResolvedCudaWinner> future =
                task.result.get_future();
        {
            std::lock_guard<std::mutex> guard(mutex_);
            if (stopRequested_ || pending_) {
                throw std::runtime_error(
                    "optimized CPU winner worker is unavailable");
            }
            pending_.emplace(std::move(task));
        }
        ready_.notify_one();
        return future.get();
    }

private:
    struct Task {
        std::vector<forevervalidator::experimental::
                            PhysicsSandboxInputEvent>
                inputs;
        std::uint32_t tick = 0u;
        std::int64_t evaluationStartTimeMs = 0;
        ConditionExecutionContext context;
        std::promise<SearchExecutionContext::ResolvedCudaWinner> result;
    };

    void Run() noexcept {
        std::optional<TimelineSamplingRuntime> own;
        std::optional<TimelineSamplingRuntime> &runtime = kept_ != nullptr ? *kept_ : own;
        std::unique_ptr<IterationEvaluator> evaluator;
        // The map loaded at once (a second or two), not when the first best
        // comes: the search would wait for it there, and so would a Stop.
        // (A failure here is met again by the first task, which reports it.)
        try {
            if (!runtime) {
                const auto started = std::chrono::steady_clock::now();
                runtime.emplace(CreateTimelineSamplingRuntime(request_, replay_, identity_));
                diagnostics::Log("search: the GPU bests' check on the CPU loaded the map in %lld ms",
                                 static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - started).count()));
            }
        } catch (...) {
        }
        for (;;) {
            std::optional<Task> task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                ready_.wait(lock, [this]() {
                    return stopRequested_ || pending_.has_value();
                });
                if (!pending_) {
                    return;
                }
                task.emplace(std::move(*pending_));
                pending_.reset();
            }
            try {
                if (!runtime) {
                    runtime.emplace(CreateTimelineSamplingRuntime(
                            request_, replay_, identity_));
                }
                if (!evaluator) {
                    const EvaluationTargetRegistration *registration =
                            FindEvaluationTarget(
                                    request_.evaluationTarget.id);
                    if (registration == nullptr) {
                        throw std::invalid_argument(
                                "winner target registration is unavailable");
                    }
                    evaluator = registration->create(
                            request_.evaluationTarget.settings,
                            kSearchTickDurationMs);
                    evaluator->BindScene(runtime->sandbox);
                }
                if (task->tick > runtime->finalTickCount) {
                    throw std::out_of_range(
                            "CUDA winner tick exceeds the Simulation horizon");
                }
                Require(runtime->sandbox.RestoreState(runtime->initialState),
                        "restoring optimized CPU winner worker");
                Require(runtime->sandbox.ReplaceInputs(task->inputs),
                "replacing optimized CPU winner inputs");
                auto view = Require(runtime->sandbox.ReadState(),
                                    "reading optimized CPU winner state");
                auto session = evaluator->CreateSession();
                std::optional<EvaluationSample> evaluation;
                // the conditions' windowed rules: over the whole run, from
                // its start to the last window's end
                const bool windowed = request_.condition && request_.condition->HasWindows();
                ConditionWindowState windows;
                for (std::uint32_t simulatedTick = 1u;
                     simulatedTick <= task->tick; ++simulatedTick) {
                    const auto previous = view;
                    view = Require(runtime->sandbox.AdvanceTicks(1u),
                                   "simulating optimized CPU winner");
                    const bool counts = !windowed || request_.condition->Tick(previous, view, task->context, windows);
                    if (static_cast<std::int64_t>(view.timeMs) >=
                        task->evaluationStartTimeMs) {
                        session->SetExecutionContext(task->context);
                        const bool eligible = !request_.condition ||
                                (windowed ? counts
                                          : request_.condition->Evaluate(
                                                    previous, view, task->context));
                        if (auto sample = eligible
                                    ? session->Observe(previous, view)
                                    : std::nullopt) {
                            evaluation = std::move(sample);
                        }
                    }
                }
                forevervalidator::experimental::PhysicsSandboxState snapshot =
                        Require(
                                runtime->sandbox.CaptureState(),
                                "capturing reference winner state");
                if (windowed) {
                    auto after = view;
                    while (!windows.failed && !after.raceCompleted &&
                           static_cast<std::int64_t>(after.timeMs) < request_.condition->WindowsEndMs() &&
                           after.timeMs < request_.simulationHorizonMs) {
                        const auto previous = after;
                        after = Require(runtime->sandbox.AdvanceTicks(1u), "simulating optimized CPU winner");
                        request_.condition->Tick(previous, after, task->context, windows);
                    }
                    if (!request_.condition->Met(windows)) evaluation.reset();
                }
                task->result.set_value(
                        {view, std::move(snapshot), std::move(evaluation)});
            } catch (...) {
                task->result.set_exception(std::current_exception());
            }
        }
    }

    SearchRequest request_;
    forevervalidator::AssetBytes replay_;
    forevervalidator::ReplayIdentity identity_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::optional<Task> pending_;
    bool stopRequested_ = false;
    std::optional<TimelineSamplingRuntime> *kept_ = nullptr;
    std::thread worker_;
};

struct CachedSearchSandbox {
    std::mutex lock;
    forevervalidator::AssetBytes replay;
    std::optional<
            forevervalidator::experimental::PhysicsSandbox>
            sandbox;
    std::optional<
            forevervalidator::experimental::PhysicsSandboxState>
            initialState;
    std::vector<
            forevervalidator::experimental::PhysicsSandboxInputEvent>
            initialInputs;
    // kept for the next restart: the best run's sampling (improvements and
    // the final one) and the GPU winners' check on optimized CPU
    std::optional<TimelineSamplingRuntime> finalSampler;
    std::optional<TimelineSamplingRuntime> winnerChecker;
};

// A cache lease is returned exactly once when its active search ends, also on
// cancellation and exceptions. The most recent two idle simulations stay warm.
using SandboxCacheKey = std::tuple<std::string, std::string, PhysicsBackend, std::uint32_t,
                                   bool, std::optional<std::uint32_t>>;
IdleLeaseCache<SandboxCacheKey, CachedSearchSandbox> gSandboxCache(2);

auto CachedSandboxFor(const SearchRequest &request) {
    return gSandboxCache.acquire({request.packDirectory, request.replayPath, request.backend,
                                  request.simulationHorizonMs, request.approximatePhysics, request.validationSeed});
}

// The device and the setup (all but the seeds, which change from one
// restart to the next): what decides a GPU batch size's speed and memory.
std::string CalibrationKey(const SearchRequest &request) {
    std::string key = std::to_string(static_cast<int>(request.backend)) + '\n' + request.packDirectory + '\n' +
            request.replayPath + '\n' + std::to_string(request.simulationHorizonMs) +
            (request.approximatePhysics ? " approximate" : "") + (request.condition ? " condition" : "");
    const auto add = [&key](const OptionConfiguration &option) {
        key += '\n' + option.id;
        for (const auto &[name, value] : option.settings) {
            if (name.find("seed") == std::string::npos && name.find("Seed") == std::string::npos)
                key += ' ' + name + '=' + value;
        }
    };
    add(request.searchAlgorithm);
    for (const OptionConfiguration &modifier : request.modifiers) add(modifier);
    add(request.evaluationTarget);
    return key;
}

// Brings a cached copy of the map (CachedSandboxFor; its lock held) to the
// race's start with the replay's inputs: loaded the first time, restored
// after.
void PrepareCachedSandbox(CachedSearchSandbox &cached,
                          const SearchRequest &request,
                          const forevervalidator::ReplayIdentity &identity,
                          const forevervalidator::experimental::PhysicsSandboxOptions &options,
                          const SearchRunControl *control) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    CheckCancellation(control);
    if (!cached.sandbox && options.backend == SimulationBackend::OptimizedCpu &&
        options.tickDurationMs == kSearchTickDurationMs) {
        // a map the app has loaded already (a race view's): copied
        std::optional<PhysicsSandbox> copy =
                CopyLoadedMap(request.packDirectory, request.replayPath, request.validationSeed);
        if (copy && copy->SetSimulationHorizonMs(request.simulationHorizonMs)) {
            ReportProgress(control, SearchProgressStage::RestoringSimulation, 0u, 0u);
            cached.replay = Require(ReadReplayFileUtf8(request.replayPath, identity), "reading cached replay");
            cached.sandbox.emplace(std::move(*copy));
            cached.initialState = Require(cached.sandbox->CaptureState(), "capturing copied initial state");
            cached.initialInputs = Require(cached.sandbox->ReadInputs(), "reading copied initial inputs");
            diagnostics::Log("search: the map is copied from the one the race view loaded");
            return;
        }
    }
    if (!cached.sandbox) {
        ReportProgress(control, SearchProgressStage::OpeningPacksDirectory, 0u, 0u);
        AssetSource source = Require(OpenSearchPacks(request.packDirectory),
                                     "opening cached pack directory");
        ReportProgress(control, SearchProgressStage::ReadingScenario, 0u, 0u);
        cached.replay = Require(ReadReplayFileUtf8(request.replayPath, identity), "reading cached replay");
        ReportProgress(control, SearchProgressStage::CreatingSimulation, 0u, 0u);
        cached.sandbox.emplace(Require(CreatePhysicsSandbox(std::move(source), options),
                                       "creating cached sandbox"));
        ReportProgress(control, SearchProgressStage::LoadingScenario, 0u, 0u);
        Require(cached.sandbox->LoadScenario({cached.replay.data(), cached.replay.size()}, identity),
                "loading scenario into cached sandbox");
        cached.initialState = Require(cached.sandbox->CaptureState(), "capturing cached initial state");
        cached.initialInputs = Require(cached.sandbox->ReadInputs(), "reading cached initial inputs");
    } else {
        ReportProgress(control, SearchProgressStage::RestoringSimulation, 0u, 0u);
        Require(cached.sandbox->RestoreState(*cached.initialState), "restoring cached initial state");
        Require(cached.sandbox->ReplaceInputs(cached.initialInputs), "restoring cached initial inputs");
    }
    // (a copy of the race view's map, or one cached for another target)
    cached.sandbox->SetRecordContactChecks(options.recordContactChecks);
}

SearchResult RunLoadedSearch(
        const SearchRequest &request,
        const forevervalidator::AssetBytes &replay,
        const forevervalidator::ReplayIdentity &identity,
        forevervalidator::experimental::PhysicsSandbox &sandbox,
        const SearchAlgorithmRegistration &searchRegistration,
        const EvaluationTargetRegistration &evaluationRegistration,
        const SearchRunControl *control,
        std::optional<TimelineSamplingRuntime> *keptFinalSampler = nullptr,
        [[maybe_unused]] std::optional<TimelineSamplingRuntime> *keptWinnerChecker = nullptr) {
    using namespace forevervalidator::experimental;

    std::unique_ptr<SearchAlgorithm> search =
            searchRegistration.create(
                    request.searchAlgorithm.settings,
                    kSearchTickDurationMs);
    std::vector<std::unique_ptr<InputMutator>> modifierPasses;
    modifierPasses.reserve(request.modifiers.size());
    for (const OptionConfiguration &modifier : request.modifiers) {
        const ModifierRegistration *const registration =
                FindModifier(modifier.id);
        modifierPasses.push_back(registration->create(
                modifier.settings, kSearchTickDurationMs));
    }
    const CompositeInputMutator mutator(std::move(modifierPasses));
    std::unique_ptr<IterationEvaluator> evaluator =
            evaluationRegistration.create(
                    request.evaluationTarget.settings,
                    kSearchTickDurationMs);
    evaluator->BindScene(sandbox);
    std::vector<PhysicsSandboxCudaModifier> cudaModifiers;
    std::optional<PhysicsSandboxCudaEvaluator> cudaEvaluator;
    ReportProgress(control, SearchProgressStage::PreparingSearch, 0u, 0u);
#if FOREVERVALIDATOR_HAS_CUDA || FOREVERVALIDATOR_HAS_HIP || \
        FOREVERVALIDATOR_HAS_TWIN
    // Approximate physics runs a session (the twin's) whatever the backend.
    if (IsGpuBackend(request.backend) || request.approximatePhysics) {
        if (!searchRegistration.supportsGpuBackends) {
            throw std::invalid_argument(
                    "GPU backend does not support search algorithm: " +
                    request.searchAlgorithm.id);
        }
        cudaModifiers = BuildCudaModifiers(
                request.modifiers, kSearchTickDurationMs);
        cudaEvaluator = BuildCudaEvaluator(
                {evaluationRegistration.id,
                 request.evaluationTarget.settings},
                kSearchTickDurationMs);
        if (cudaEvaluator) evaluator->CompleteGpuEvaluator(*cudaEvaluator);
    }
#endif
    const SearchRunControl *executionControl = control;
    SearchRunControl instrumentedControl;
    // improvements are sampled on the runtime the final sampling uses, kept
    // between restarts when the caller keeps one (one at a time: the
    // improvements' sampling ends before the final one)
    std::optional<TimelineSamplingRuntime> ownImprovementSampler;
    std::optional<TimelineSamplingRuntime> &improvementSampler =
            keptFinalSampler != nullptr ? *keptFinalSampler : ownImprovementSampler;
    std::unique_ptr<AsyncImprovementTimelineSampler>
            asyncImprovementSampler;
    std::uint64_t sampledImprovementCount = 0u;
    bool sampledBaseline = false;
#if FOREVERVALIDATOR_HAS_CUDA || FOREVERVALIDATOR_HAS_HIP || \
        FOREVERVALIDATOR_HAS_TWIN
    std::unique_ptr<OptimizedCpuWinnerWorker> cudaWinnerWorker;
    if (IsGpuBackend(request.backend) || request.approximatePhysics) {
        cudaWinnerWorker = std::make_unique<OptimizedCpuWinnerWorker>(
                request, replay, identity, keptWinnerChecker);
    }
#endif
    if (control != nullptr && control->liveChanged &&
        control->sampleImprovementTimelines) {
        instrumentedControl = *control;
        const auto downstreamLiveChanged = control->liveChanged;
#if FOREVERVALIDATOR_HAS_CUDA || FOREVERVALIDATOR_HAS_HIP || \
        FOREVERVALIDATOR_HAS_TWIN
        const bool asynchronousCpuSampling =
                (IsGpuBackend(request.backend) || request.approximatePhysics) &&
                static_cast<bool>(control->improvementTimelineSampled);
#else
        constexpr bool asynchronousCpuSampling = false;
#endif
        if (asynchronousCpuSampling) {
            asyncImprovementSampler =
                    std::make_unique<AsyncImprovementTimelineSampler>(
                            request,
                            replay,
                            identity,
                            control,
                            control->improvementTimelineSampled,
                            keptFinalSampler);
        }
        instrumentedControl.liveChanged =
                [&, downstreamLiveChanged](
                        const SearchLiveUpdate &live) {
                    const bool initialBaseline =
                            live.winnerSource ==
                                    SearchWinnerSource::Baseline &&
                            !sampledBaseline;
                    const bool improvedMutation =
                            live.winnerSource ==
                                    SearchWinnerSource::Mutation &&
                            live.mutationImprovementCount >
                                    sampledImprovementCount;
                    if (asyncImprovementSampler) {
                        downstreamLiveChanged(live);
                        if (!initialBaseline && !improvedMutation) {
                            return;
                        }
                        asyncImprovementSampler->Submit(live);
                        if (initialBaseline) {
                            sampledBaseline = true;
                        } else {
                            sampledImprovementCount =
                                    live.mutationImprovementCount;
                        }
                        return;
                    }
                    if (!initialBaseline && !improvedMutation) {
                        downstreamLiveChanged(live);
                        return;
                    }
                    if (!improvementSampler) {
                        improvementSampler.emplace(
                                CreateTimelineSamplingRuntime(
                                        request,
                                        replay,
                                        identity));
                    }
                    SearchLiveUpdate enriched = live;
                    enriched.bestTimeline = SampleTimeline(
                            *improvementSampler,
                            live.bestInputs,
                            control,
                            false);
                    downstreamLiveChanged(enriched);
                    if (initialBaseline) {
                        sampledBaseline = true;
                    } else {
                        sampledImprovementCount =
                                live.mutationImprovementCount;
                    }
                };
        executionControl = &instrumentedControl;
    }

    SearchResult result = [&]() {
        try {
            const double searchStartedTimeSeconds =
                    std::chrono::duration<double>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
            SearchResult completed = search->Run({
                    sandbox,
                    kSearchTickDurationMs,
                    mutator,
                    *evaluator,
                    executionControl,
                    ApproximateCpuThreads(request) != 0u
                            ? ApproximateCpuBatchSize(ApproximateCpuThreads(request))
                            : request.parallelSampleCount,
                    request.calibrateCudaParallelSampleCount &&
                            ApproximateCpuThreads(request) == 0u,
                    cudaModifiers.empty() ? nullptr : &cudaModifiers,
                    cudaEvaluator ? &*cudaEvaluator : nullptr,
#if FOREVERVALIDATOR_HAS_CUDA || FOREVERVALIDATOR_HAS_HIP || \
        FOREVERVALIDATOR_HAS_TWIN
                    cudaWinnerWorker
                            ? [worker = cudaWinnerWorker.get(), control](
                                      const std::vector<
                                              PhysicsSandboxInputEvent>
                                      &inputs,
                                      std::int64_t evaluationStartTimeMs,
                                      std::uint32_t tick,
                                      const ConditionExecutionContext &context) {
                                  if (control != nullptr &&
                                      control->cudaWinnerResolved) {
                                      control->cudaWinnerResolved();
                                  }
                                  return worker->Resolve(
                                          inputs, evaluationStartTimeMs,
                                          tick, context);
                              }
                            : std::function<SearchExecutionContext::
                                      ResolvedCudaWinner(
                                              const std::vector<
                                              PhysicsSandboxInputEvent>
                                              &,
                                              std::int64_t,
                                              std::uint32_t,
                                              const ConditionExecutionContext &)>{},
#else
                    {},
#endif
                    request.simulationHorizonMs,
                    request.condition ? &*request.condition : nullptr,
                    searchStartedTimeSeconds,
                    request.approximatePhysics,
                    ApproximateCpuThreads(request),
                    CalibrationKey(request),
                    request.approximateTolerancePercent
            });
            if (asyncImprovementSampler) {
                const std::exception_ptr failure =
                        asyncImprovementSampler->Stop(false);
                if (failure) {
                    std::rethrow_exception(failure);
                }
            }
            return completed;
        } catch (...) {
            if (asyncImprovementSampler) {
                static_cast<void>(
                        asyncImprovementSampler->Stop(true));
            }
            throw;
        }
    }();
    CheckCancellation(control);
    if (control == nullptr || control->sampleBestTimeline) {
        result.bestTimeline = SampleBestTimeline(
                request, replay, identity, result.bestInputs, control, keptFinalSampler);
    }
    return result;
}

std::vector<forevervalidator::experimental::PhysicsSandboxInputEvent>
BuildBaselineOrThrow(
        const SearchRequest &request,
        const std::vector<
                forevervalidator::experimental::PhysicsSandboxInputEvent>
                &canonicalInputs) {
    InputScriptBaselineResult baseline = BuildInputScriptBaseline(
            canonicalInputs,
            request.baseInputCommands,
            kSearchTickDurationMs);
    if (!baseline) {
        throw std::invalid_argument(*baseline.error);
    }
    ConvertKeyboardSteeringToAnalog(baseline.events);
    return std::move(baseline.events);
}

// A pool worker's thread with a search thread's stack (the default is 1 MB on
// Windows: too little for a GPU search's set-up).
class SearchWorkerThread {
public:
    explicit SearchWorkerThread(std::function<void()> body)
        : body_(std::make_unique<std::function<void()>>(std::move(body))) {
#if defined(_WIN32)
        handle_ = CreateThread(nullptr, kSearchThreadStackBytes, &Entry, body_.get(),
                               STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (handle_ == nullptr) {
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                    "starting a search worker");
        }
#else
        pthread_attr_t attributes;
        pthread_attr_init(&attributes);
        pthread_attr_setstacksize(&attributes, kSearchThreadStackBytes);
        const int error = pthread_create(&thread_, &attributes, &Entry, body_.get());
        pthread_attr_destroy(&attributes);
        if (error != 0) {
            throw std::system_error(error, std::generic_category(), "starting a search worker");
        }
        started_ = true;
#endif
    }
    SearchWorkerThread(SearchWorkerThread &&other) noexcept
        : body_(std::move(other.body_)),
#if defined(_WIN32)
          handle_(std::exchange(other.handle_, nullptr)) {
    }
#else
          thread_(other.thread_),
          started_(std::exchange(other.started_, false)) {
    }
#endif
    SearchWorkerThread(const SearchWorkerThread &) = delete;
    SearchWorkerThread &operator=(const SearchWorkerThread &) = delete;
    SearchWorkerThread &operator=(SearchWorkerThread &&) = delete;
    ~SearchWorkerThread() {
        if (joinable()) join();
    }

    bool joinable() const {
#if defined(_WIN32)
        return handle_ != nullptr;
#else
        return started_;
#endif
    }
    void join() {
#if defined(_WIN32)
        WaitForSingleObject(handle_, INFINITE);
        CloseHandle(handle_);
        handle_ = nullptr;
#else
        pthread_join(thread_, nullptr);
        started_ = false;
#endif
    }

private:
    // Just below normal priority: a search that keeps every core busy (or
    // more threads than cores) never takes the CPU from the window, the
    // system or the game; on an idle computer it loses nothing.
    static void LowerPriority() {
#if defined(_WIN32)
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        SetThreadDescription(GetCurrentThread(), L"Search worker");
#elif defined(__linux__)
        // (named for the log's stacks of a stuck search)
        pthread_setname_np(pthread_self(), "Search worker");
        // (a thread's own nice value on Linux)
        setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 5);
#endif
    }
#if defined(_WIN32)
    static DWORD WINAPI Entry(void *body) {
        LowerPriority();
        (*static_cast<std::function<void()> *>(body))();
        return 0;
    }
#else
    static void *Entry(void *body) {
        LowerPriority();
        (*static_cast<std::function<void()> *>(body))();
        return nullptr;
    }
#endif

    std::unique_ptr<std::function<void()>> body_;
#if defined(_WIN32)
    HANDLE handle_ = nullptr;
#else
    pthread_t thread_{};
    bool started_ = false;
#endif
};

struct CpuWorkerState {
    std::optional<SearchStatisticsUpdate> statistics;
    std::optional<SearchLiveUpdate> live;
    std::optional<SearchResult> result;
    std::exception_ptr failure;
    bool done = false;
    // a machine of another computer that failed: the search goes on without it
    bool dropped = false;
};

bool BetterEvaluation(const IterationEvaluator &evaluator,
                      const EvaluationSample &candidate,
                      std::size_t candidateInputCount,
                      const EvaluationSample &incumbent,
                      std::size_t incumbentInputCount) {
    return ImprovesSearchResult(
            evaluator,
            candidate,
            candidateInputCount,
            incumbent,
            incumbentInputCount);
}

bool PreferEvaluation(
        const IterationEvaluator &evaluator,
        const EvaluationSample &candidate,
        std::size_t candidateInputCount,
        SearchWinnerSource candidateSource,
        std::optional<std::uint64_t> candidateIteration,
        const EvaluationSample &incumbent,
        std::size_t incumbentInputCount,
        SearchWinnerSource incumbentSource,
        std::optional<std::uint64_t> incumbentIteration) {
    if (evaluator.IsBetter(candidate, incumbent)) {
        return true;
    }
    if (!evaluator.IsEquivalent(candidate, incumbent)) {
        return false;
    }
    if (candidateInputCount != incumbentInputCount) {
        return candidateInputCount < incumbentInputCount;
    }
    if (candidateSource != incumbentSource) {
        return candidateSource == SearchWinnerSource::Baseline;
    }
    return candidateIteration.value_or(0u) <
            incumbentIteration.value_or(0u);
}

EvaluationSample SampleOf(const SearchLiveUpdate &live) {
    return {live.bestScore, live.bestEvaluationTimeMs,
            live.bestEvaluationDescription, live.objectiveScores,
            live.metricValues};
}

EvaluationSample SampleOf(const SearchResult &result) {
    return {result.bestScore, result.bestEvaluationTimeMs,
            result.bestEvaluationDescription, result.objectiveScores,
            result.metricValues};
}

// Workers on one search, sharing its best: CPU threads, or one per GPU (each
// search through runOnDevice) when gpuDevices are given.
SearchResult RunWorkerPool(
        const SearchRequest &request,
        const SearchAlgorithmRegistration &searchRegistration,
        const EvaluationTargetRegistration &evaluationRegistration,
        const SearchRunControl *control,
        const std::vector<SearchDevice> &gpuDevices = {},
        const DeviceSearchRunner *runOnDevice = nullptr) {
    CheckCancellation(control);
    const bool gpu = !gpuDevices.empty();
    if (gpu) {
        if (runOnDevice == nullptr || !searchRegistration.supportsGpuBackends) {
            throw std::invalid_argument(
                    "GPU backends do not support search algorithm: " +
                    request.searchAlgorithm.id);
        }
    } else {
        if (request.parallelSampleCount == 0u ||
            request.parallelSampleCount > kMaximumCpuWorkerCount) {
            throw std::invalid_argument(
                    "CPU worker count must be between 1 and " +
                    std::to_string(kMaximumCpuWorkerCount));
        }
        if (!searchRegistration.supportsMultiThreadedCpu) {
            throw std::invalid_argument(
                    "multi-threaded CPU does not support search algorithm: " +
                    request.searchAlgorithm.id);
        }
    }

    const auto started = std::chrono::steady_clock::now();
    const std::uint32_t workerCount = gpu
            ? static_cast<std::uint32_t>(gpuDevices.size())
            : request.parallelSampleCount;
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;

    const ReplayIdentity identity{request.replayPath};
    // the map stays loaded from one search to the next (CachedSandboxFor)
    SearchRequest sourceRequest = request;
    sourceRequest.backend = PhysicsBackend::OptimizedCpu;
    const auto cachedSource = CachedSandboxFor(sourceRequest);
    std::lock_guard<std::mutex> sourceGuard(cachedSource->lock);
    PrepareCachedSandbox(*cachedSource, sourceRequest, identity,
                         CanonicalOptions(request, SimulationBackend::OptimizedCpu), control);
    PhysicsSandbox &sourceSandbox = *cachedSource->sandbox;
    const AssetBytes &replay = cachedSource->replay;
    const std::vector<SandboxInputEvent> canonicalInputs = cachedSource->initialInputs;
    ReportProgress(
            control, SearchProgressStage::ApplyingBaselineInputs, 0u, 0u);
    Require(sourceSandbox.ReplaceInputs(BuildBaselineOrThrow(
                    request,
                    canonicalInputs)),
            "applying shared CPU baseline");
    const std::vector<SandboxInputEvent> originalBaselineInputs =
            Require(sourceSandbox.ReadInputs(),
                    "reading shared CPU baseline inputs");

    // (a GPU worker's search loads its own)
    std::vector<PhysicsSandbox> workerSandboxes;
    workerSandboxes.reserve(workerCount);
    for (std::uint32_t workerIndex = 0u;
         !gpu && workerIndex < workerCount; ++workerIndex) {
        workerSandboxes.push_back(Require(
                ClonePhysicsSandbox(sourceSandbox),
                "cloning shared CPU sandbox"));
        ReportProgress(control,
                       SearchProgressStage::PreparingSearch,
                       workerIndex + 1u,
                       workerCount);
    }
    std::unique_ptr<IterationEvaluator> evaluator =
            evaluationRegistration.create(
                    request.evaluationTarget.settings,
                    kSearchTickDurationMs);
    evaluator->BindScene(sourceSandbox);
    std::mutex evaluatorMutex;
    const auto betterShared =
            [&](const auto &candidate, const auto &incumbent) {
                std::lock_guard<std::mutex> guard(evaluatorMutex);
                return BetterEvaluation(
                        *evaluator,
                        SampleOf(candidate), candidate.bestInputs.size(),
                        SampleOf(incumbent), incumbent.bestInputs.size());
            };
    const auto preferShared =
            [&](const auto &candidate, const auto &incumbent) {
                std::lock_guard<std::mutex> guard(evaluatorMutex);
                return PreferEvaluation(
                        *evaluator,
                        SampleOf(candidate), candidate.bestInputs.size(),
                        candidate.winnerSource,
                        candidate.winningIterationIndex,
                        SampleOf(incumbent), incumbent.bestInputs.size(),
                        incumbent.winnerSource,
                        incumbent.winningIterationIndex);
            };
    std::mutex stateMutex;
    std::mutex upstreamControlMutex;
    std::condition_variable stateChanged;
    std::vector<CpuWorkerState> states(workerCount);
    std::atomic_bool internalCancellation{false};
    // A custom (scripted) target can find runs that are each better at
    // something: which one stays best depends on the order they are ranked.
    // This computer's CPU threads rank every attempt in candidate order, so a
    // search gives the same result each time. A pool of devices (GPUs report
    // no attempts; other machines send only their best) or a pool taking its
    // candidates from a larger search (it sees only some of them) ranks each
    // worker's own best instead, as for other targets.
    const bool scripted = request.evaluationTarget.id ==
                    kScriptedTargetEvaluationId &&
            !gpu && !(control != nullptr && control->claimIterations);
    std::optional<SearchLiveUpdate> scriptedBest;
    std::map<std::uint64_t, std::optional<SearchLiveUpdate>>
            scriptedPending;
    std::uint64_t scriptedNextIteration = 0u;
    std::uint64_t scriptedImprovementCount = 0u;
    std::optional<std::chrono::steady_clock::duration>
            scriptedLastImprovementElapsed;
    bool scriptedBaselineSeen = false;
    const bool autoPromoteBest = *ParseBoolean(
            request.searchAlgorithm.settings.at(
                    "autoPromoteBest"));
    // A tree-search portfolio runs its first workers as basic bruteforce;
    // every worker shares the promoted best.
    const SearchAlgorithmRegistration *const flatRegistration =
            FindSearchAlgorithm(kBasicBruteForceSearchId);
    std::uint32_t flatWorkerCount = 0u;
    std::uint32_t migrationSeconds = 0u;
    // Tree-based searches also choose portfolio and island policies.
    const std::optional<TreeSearchSettings> treeSettings =
            request.searchAlgorithm.id == kTreeSearchId
            ? ParseTreeSearchSettings(request.searchAlgorithm.settings)
            : request.searchAlgorithm.id == kAdaptiveEscalationSearchId
            ? ParseAdaptiveEscalationSettings(
                      request.searchAlgorithm.settings)
            : std::nullopt;
    if (treeSettings) {
        flatWorkerCount = gpu ? 0u : treeSettings->flatWorkerCount;
        migrationSeconds = treeSettings->migrationSeconds;
    }
    // GPU workers take their candidates from one sequence, a batch at a time.
    std::atomic<std::uint64_t> nextGpuIteration{0u};
    // the first GPU device's own stages (loading, calibrating) show until the
    // search's first result: a remote one's take seconds
    std::atomic_bool deviceStagesShown{gpu};
    std::optional<EvaluationSample> promotedEvaluation;
    std::optional<SearchLiveUpdate> sharedBest;   // the search's best so far (devices of other machines learn it)
    std::vector<SandboxInputEvent> promotedInputs;
    std::uint64_t revision = 0u;
    std::size_t finishedWorkerCount = 0u;
    std::vector<SearchWorkerThread> workers;
    workers.reserve(workerCount);
    try {
        for (std::uint32_t workerIndex = 0u;
             workerIndex < workerCount;
             ++workerIndex) {
            workers.emplace_back([&, workerIndex]() {
                try {
                    SearchRequest workerRequest = request;
                    if (gpu) {
                        const SearchDevice &device = gpuDevices[workerIndex];
                        workerRequest.backend = device.backend;
                        workerRequest.parallelSampleCount = device.parallelSampleCount;
                        workerRequest.calibrateCudaParallelSampleCount = device.calibrate;
                        workerRequest.remoteDevice = device.remote;
                    } else {
                        workerRequest.backend = PhysicsBackend::OptimizedCpu;
                        workerRequest.parallelSampleCount = 1u;
                        workerRequest.calibrateCudaParallelSampleCount = false;
                    }

                    SearchRunControl workerControl;
                    if (control != nullptr) {
                        workerControl = *control;
                    }
                    // (the pool reports its devices' counts itself)
                    workerControl.deviceIterationsChanged = nullptr;
                    if (!gpu) workerControl.cpuWorkerIndex = workerIndex;
                    const auto upstreamStop = workerControl.stopRequested;
                    workerControl.stopRequested =
                            [&, upstreamStop]() {
                                if (internalCancellation.load(
                                            std::memory_order_relaxed)) {
                                    return true;
                                }
                                std::lock_guard<std::mutex> guard(
                                        upstreamControlMutex);
                                return upstreamStop && upstreamStop();
                            };
                    const auto upstreamCancellation =
                            workerControl.cancellationRequested;
                    workerControl.cancellationRequested =
                            [&, upstreamCancellation]() {
                                if (internalCancellation.load(
                                            std::memory_order_relaxed)) {
                                    return true;
                                }
                                std::lock_guard<std::mutex> guard(
                                        upstreamControlMutex);
                                return upstreamCancellation &&
                                        upstreamCancellation();
                            };
                    const auto upstreamBegin =
                            workerControl.beginIteration;
                    workerControl.beginIteration =
                            [&, upstreamBegin]() {
                                std::lock_guard<std::mutex> guard(
                                        upstreamControlMutex);
                                return !upstreamBegin || upstreamBegin();
                            };
                    workerControl.progressChanged = {};
                    if (gpu && workerIndex == 0u) {
                        workerControl.progressChanged =
                                [&](const SearchProgress &progress) {
                                    if (!deviceStagesShown.load()) return;
                                    std::lock_guard<std::mutex> guard(
                                            upstreamControlMutex);
                                    ReportProgress(control, progress.stage,
                                                   progress.completedWork,
                                                   progress.totalWork);
                                };
                    }
                    workerControl.cudaBatchSizeChanged = {};
                    workerControl.searchBest = [&]() -> std::optional<SearchLiveUpdate> {
                        std::lock_guard<std::mutex> guard(stateMutex);
                        return sharedBest;
                    };
                    workerControl.preferLive =
                            [&](const SearchLiveUpdate &candidate,
                                const SearchLiveUpdate &incumbent) {
                                return preferShared(candidate, incumbent);
                            };
                    workerControl.statisticsChanged =
                            [&, workerIndex](
                                    const SearchStatisticsUpdate &statistics) {
                                std::lock_guard<std::mutex> guard(stateMutex);
                                states[workerIndex].statistics = statistics;
                                ++revision;
                                stateChanged.notify_one();
                            };
                    workerControl.liveChanged =
                            [&, workerIndex](
                                    const SearchLiveUpdate &live) {
                                std::lock_guard<std::mutex> guard(
                                        stateMutex);
                                if (autoPromoteBest && !scripted &&
                                    live.winnerSource ==
                                            SearchWinnerSource::Mutation &&
                                    (!promotedEvaluation ||
                                     ImprovesSearchResult(
                                             *evaluator,
                                             SampleOf(live),
                                             live.bestInputs.size(),
                                             *promotedEvaluation,
                                             promotedInputs.size()))) {
                                    promotedEvaluation = SampleOf(live);
                                    promotedInputs =
                                            live.bestInputs;
                                }
                                states[workerIndex].live = live;
                                ++revision;
                                stateChanged.notify_one();
                            };
                    if (scripted) {
                        workerControl.attemptCompleted =
                                [&](std::optional<std::uint64_t> index,
                                    std::optional<SearchLiveUpdate> attempt) {
                                    std::lock_guard<std::mutex> guard(
                                            stateMutex);
                                    if (!index) {
                                        if (!scriptedBaselineSeen) {
                                            scriptedBaselineSeen = true;
                                            scriptedBest = std::move(attempt);
                                        }
                                    } else {
                                        scriptedPending.emplace(
                                                *index,
                                                std::move(attempt));
                                    }
                                    while (scriptedBaselineSeen) {
                                        auto pending = scriptedPending.find(
                                                scriptedNextIteration);
                                        if (pending == scriptedPending.end()) {
                                            break;
                                        }
                                        if (pending->second &&
                                            (!scriptedBest || betterShared(
                                                    *pending->second,
                                                    *scriptedBest))) {
                                            scriptedBest =
                                                    *pending->second;
                                            ++scriptedImprovementCount;
                                            scriptedLastImprovementElapsed =
                                                    std::chrono::steady_clock::now() -
                                                    started;
                                            if (autoPromoteBest) {
                                                promotedEvaluation =
                                                        SampleOf(*scriptedBest);
                                                promotedInputs =
                                                        scriptedBest->bestInputs;
                                            }
                                        }
                                        scriptedPending.erase(pending);
                                        ++scriptedNextIteration;
                                    }
                                    ++revision;
                                    stateChanged.notify_one();
                                };
                    }
                    workerControl.promotedBaselineInputs =
                            [&, lastAdoption = std::chrono::steady_clock::
                                        now()]() mutable
                            -> std::optional<
                                    std::vector<SandboxInputEvent>> {
                                if (!autoPromoteBest) {
                                    return std::nullopt;
                                }
                                // a device of a larger search (a machine's
                                // CPU): the search's shared best first
                                if (!gpu && control != nullptr &&
                                    control->promotedBaselineInputs) {
                                    if (std::optional<std::vector<SandboxInputEvent>> shared =
                                                control->promotedBaselineInputs()) {
                                        return shared;
                                    }
                                }
                                // Islands: between migrations a worker
                                // follows its own improvements.
                                if (migrationSeconds != 0u) {
                                    const auto now =
                                            std::chrono::steady_clock::now();
                                    if (now - lastAdoption <
                                        std::chrono::seconds(
                                                migrationSeconds)) {
                                        return std::nullopt;
                                    }
                                    lastAdoption = now;
                                }
                                std::lock_guard<std::mutex> guard(
                                        stateMutex);
                                if (!promotedEvaluation) {
                                    return std::nullopt;
                                }
                                // a GPU starts over from a shared best: only
                                // from a better one than its own
                                const std::optional<SearchLiveUpdate> &own =
                                        states[workerIndex].live;
                                if (gpu && own) {
                                    std::lock_guard<std::mutex> evaluating(evaluatorMutex);
                                    if (!BetterEvaluation(*evaluator, *promotedEvaluation,
                                                          promotedInputs.size(), SampleOf(*own),
                                                          own->bestInputs.size())) {
                                        return std::nullopt;
                                    }
                                }
                                return promotedInputs;
                            };
                    if (gpu) {
                        workerControl.claimIterations =
                                [&](std::uint32_t count) {
                                    return nextGpuIteration.fetch_add(
                                            count, std::memory_order_relaxed);
                                };
                    }
                    if (control != nullptr && control->iterationLimit) {
                        const std::uint64_t total =
                                *control->iterationLimit;
                        workerControl.iterationLimit =
                                total / workerCount +
                                (workerIndex < total % workerCount
                                         ? 1u
                                         : 0u);
                    }
                    // (within the range a larger search gave this one: a group's machine)
                    const std::uint64_t upstreamOffset = control != nullptr ? control->iterationIndexOffset : 0u;
                    const std::uint64_t upstreamStride =
                            control != nullptr && control->iterationIndexStride != 0u ? control->iterationIndexStride : 1u;
                    workerControl.iterationIndexOffset = upstreamOffset + workerIndex * upstreamStride;
                    workerControl.iterationIndexStride = upstreamStride * workerCount;
                    workerControl.sampleImprovementTimelines = false;
                    workerControl.sampleBestTimeline = false;
                    // a GPU of this computer keeps its map loaded from one
                    // search to the next (its module's CachedSandboxFor)
                    workerControl.reuseLoadedSandbox = gpu && workerRequest.remoteDevice.empty();

                    const SearchAlgorithmRegistration *workerRegistration =
                            &searchRegistration;
                    if (workerIndex < flatWorkerCount) {
                        workerRegistration = flatRegistration;
                        OptionSettings flatSettings =
                                flatRegistration->defaultSettings;
                        flatSettings["autoPromoteBest"] =
                                autoPromoteBest ? "true" : "false";
                        workerRequest.searchAlgorithm = {
                                kBasicBruteForceSearchId,
                                std::move(flatSettings)};
                    }

                    SearchResult result = gpu
                            ? (*runOnDevice)(workerRequest, &workerControl)
                            : RunLoadedSearch(
                                      workerRequest,
                                      replay,
                                      identity,
                                      workerSandboxes[workerIndex],
                                      *workerRegistration,
                                      evaluationRegistration,
                                      &workerControl);
                    std::lock_guard<std::mutex> guard(stateMutex);
                    states[workerIndex].result = std::move(result);
                    states[workerIndex].done = true;
                    ++finishedWorkerCount;
                    ++revision;
                    stateChanged.notify_one();
                } catch (...) {
                    // A machine lent from another computer that fails (its
                    // connection, its own setup) leaves the search to the
                    // others; any other failure ends the search.
                    const std::exception_ptr failure = std::current_exception();
                    bool dropped = false;
                    if (gpu && !gpuDevices[workerIndex].remote.empty()) {
                        try {
                            std::rethrow_exception(failure);
                        } catch (const SearchCancelled &) {
                        } catch (const NoEligibleEvaluation &) {
                        } catch (const std::exception &error) {
                            dropped = true;
                            diagnostics::Log("search: the remote device %s dropped out: %s",
                                             gpuDevices[workerIndex].remote.c_str(), error.what());
                        } catch (...) {
                        }
                    }
                    if (!dropped) {
                        internalCancellation.store(
                                true, std::memory_order_relaxed);
                    }
                    std::lock_guard<std::mutex> guard(stateMutex);
                    states[workerIndex].failure = failure;
                    states[workerIndex].dropped = dropped;
                    states[workerIndex].done = true;
                    ++finishedWorkerCount;
                    ++revision;
                    stateChanged.notify_one();
                }
            });
        }
    } catch (...) {
        internalCancellation.store(true, std::memory_order_relaxed);
        for (SearchWorkerThread &worker : workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        throw;
    }

    std::optional<SearchLiveUpdate> aggregateBest;
    std::uint64_t aggregateImprovementCount = 0u;
    std::optional<std::chrono::steady_clock::duration>
            lastImprovementElapsed;
    std::uint64_t publishedRevision = 0u;
    std::size_t completedWorkers = 0u;
    bool searchingReported = false;
    std::unique_ptr<TimelineSamplingRuntime> timelineSampler;
    auto nextReduction =
            std::chrono::steady_clock::now() +
            std::chrono::milliseconds(100);
    try {
        while (completedWorkers < workerCount) {
            std::vector<std::optional<SearchStatisticsUpdate>>
                    statisticsUpdates;
            std::vector<std::optional<SearchLiveUpdate>> liveUpdates;
            std::optional<SearchLiveUpdate> scriptedCandidate;
            std::uint64_t observedScriptedImprovements = 0u;
            std::optional<std::chrono::steady_clock::duration>
                    observedScriptedLastImprovement;
            {
                std::unique_lock<std::mutex> lock(stateMutex);
                stateChanged.wait_until(
                        lock,
                        nextReduction,
                        [&]() {
                            return finishedWorkerCount == workerCount;
                        });
                if (revision == publishedRevision) {
                    nextReduction =
                            std::chrono::steady_clock::now() +
                            std::chrono::milliseconds(100);
                    continue;
                }
                publishedRevision = revision;
                completedWorkers = finishedWorkerCount;
                statisticsUpdates.reserve(states.size());
                liveUpdates.reserve(states.size());
                for (const CpuWorkerState &state : states) {
                    statisticsUpdates.push_back(state.statistics);
                    liveUpdates.push_back(state.live);
                }
                if (scripted) {
                    scriptedCandidate = scriptedBest;
                    observedScriptedImprovements =
                            scriptedImprovementCount;
                    observedScriptedLastImprovement =
                            scriptedLastImprovementElapsed;
                }
                nextReduction =
                        std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(100);
            }

            std::uint64_t statisticsIterations = 0u;
            bool haveStatistics = false;
            for (const auto &statistics : statisticsUpdates) {
                if (!statistics) {
                    continue;
                }
                haveStatistics = true;
                statisticsIterations += statistics->iterations;
            }
            if (haveStatistics && control != nullptr &&
                control->statisticsChanged) {
                control->statisticsChanged({
                        statisticsIterations,
                        std::chrono::steady_clock::now() - started});
            }
            // (several devices: each one's count too)
            if (gpu && haveStatistics && control != nullptr &&
                control->deviceIterationsChanged) {
                std::vector<std::uint64_t> counts;
                counts.reserve(statisticsUpdates.size());
                for (const auto &statistics : statisticsUpdates) {
                    counts.push_back(statistics ? statistics->iterations : 0u);
                }
                control->deviceIterationsChanged(counts);
            }

            std::optional<SearchLiveUpdate> candidate;
            std::uint64_t iterations = 0u;
            std::uint64_t evaluatorCalls = 0u;
            std::uint64_t totalMutationCount = 0u;
            for (const auto &live : liveUpdates) {
                if (!live) {
                    continue;
                }
                iterations += live->iterations;
                evaluatorCalls += live->evaluatorCalls;
                totalMutationCount += live->totalMutationCount;
                if (!scripted &&
                    (!candidate || preferShared(*live, *candidate))) {
                    candidate = live;
                }
            }
            if (scripted) candidate = std::move(scriptedCandidate);
            if (!candidate) {
                continue;
            }
            if (!searchingReported) {
                {
                    std::lock_guard<std::mutex> guard(upstreamControlMutex);
                    deviceStagesShown = false;
                }
                ReportProgress(
                        control,
                        SearchProgressStage::Mutations,
                        iterations,
                        0u);
                searchingReported = true;
            }

            bool improved = false;
            if (scripted) {
                improved = observedScriptedImprovements >
                        aggregateImprovementCount;
                aggregateBest = candidate;
                aggregateImprovementCount =
                        observedScriptedImprovements;
                lastImprovementElapsed =
                        observedScriptedLastImprovement;
            } else {
                const bool improvesResult = aggregateBest &&
                        betterShared(*candidate, *aggregateBest);
                if (!aggregateBest ||
                    preferShared(*candidate, *aggregateBest)) {
                    improved = candidate->winnerSource ==
                                    SearchWinnerSource::Mutation &&
                            (!aggregateBest || improvesResult);
                    aggregateBest = candidate;
                    if (improved) {
                        ++aggregateImprovementCount;
                        lastImprovementElapsed =
                                std::chrono::steady_clock::now() - started;
                    }
                }
            }
            if (aggregateBest) {
                std::lock_guard<std::mutex> guard(stateMutex);
                sharedBest = aggregateBest;
            }
            if (control != nullptr && control->liveChanged &&
                aggregateBest) {
                SearchLiveUpdate aggregate = *aggregateBest;
                if (improved &&
                    aggregate.winnerSource == SearchWinnerSource::Mutation) {
                    if (!timelineSampler) {
                        timelineSampler =
                                std::make_unique<TimelineSamplingRuntime>(
                                        CloneTimelineSamplingRuntime(
                                                sourceSandbox,
                                                request.simulationHorizonMs));
                    }
                    aggregate.bestTimeline = SampleTimeline(
                            *timelineSampler,
                            aggregate.bestInputs,
                            control,
                            false);
                } else {
                    aggregate.bestTimeline.clear();
                }
                aggregate.iterations = iterations;
                aggregate.evaluatorCalls = evaluatorCalls;
                aggregate.mutationImprovementCount =
                        aggregateImprovementCount;
                aggregate.totalMutationCount = totalMutationCount;
                aggregate.elapsed =
                        std::chrono::steady_clock::now() - started;
                aggregate.lastImprovementElapsed =
                        lastImprovementElapsed;
                control->liveChanged(aggregate);
            }
        }
    } catch (...) {
        internalCancellation.store(true, std::memory_order_relaxed);
        stateChanged.notify_all();
        for (SearchWorkerThread &worker : workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        throw;
    }

    for (SearchWorkerThread &worker : workers) {
        worker.join();
    }
    CheckCancellation(control);

    // (devices that dropped out count only when none is left)
    const bool anyKept = std::any_of(
            states.begin(), states.end(),
            [](const CpuWorkerState &state) { return !state.dropped; });
    for (const CpuWorkerState &state : states) {
        if (!state.failure || (state.dropped && anyKept)) {
            continue;
        }
        try {
            std::rethrow_exception(state.failure);
        } catch (const SearchCancelled &) {
            continue;
        }
    }
    for (const CpuWorkerState &state : states) {
        if (state.failure && !(state.dropped && anyKept)) {
            std::rethrow_exception(state.failure);
        }
    }

    if (scripted) {
        // Stop can leave gaps in the strided worker indices. Fold all
        // completed attempts in logical order before publishing the session.
        for (const auto &[index, attempt] : scriptedPending) {
            static_cast<void>(index);
            if (attempt &&
                (!scriptedBest ||
                 betterShared(*attempt, *scriptedBest))) {
                scriptedBest = *attempt;
                ++scriptedImprovementCount;
                scriptedLastImprovementElapsed =
                        std::chrono::steady_clock::now() - started;
            }
        }
    }

    std::optional<std::size_t> bestWorker;
    std::uint64_t iterations = 0u;
    std::uint64_t evaluatorCalls = 0u;
    std::uint64_t totalMutationCount = 0u;
    for (std::size_t index = 0u; index < states.size(); ++index) {
        if (states[index].dropped) {
            continue;
        }
        if (!states[index].result) {
            throw std::runtime_error(
                    "search worker completed without a search result");
        }
        const SearchResult &result = *states[index].result;
        iterations += result.iterations;
        evaluatorCalls += result.evaluatorCalls;
        totalMutationCount += result.totalMutationCount;
        if (!bestWorker ||
            preferShared(result, *states[*bestWorker].result)) {
            bestWorker = index;
        }
    }

    SearchResult result =
            std::move(*states[*bestWorker].result);
    if (scripted) {
        if (!scriptedBest) {
            throw std::runtime_error(
                    "no attempt satisfied the custom target");
        }
        const std::int64_t evaluationTimeMs =
                static_cast<std::int64_t>(
                        scriptedBest->bestEvaluationTimeMs);
        if (evaluationTimeMs < 0 ||
            evaluationTimeMs % kSearchTickDurationMs != 0 ||
            evaluationTimeMs > request.simulationHorizonMs) {
            throw std::runtime_error(
                    "custom target winner time is not a whole tick");
        }
        PhysicsSandbox winnerSandbox = Require(
                ClonePhysicsSandbox(sourceSandbox),
                "cloning custom target winner sandbox");
        Require(winnerSandbox.ReplaceInputs(
                        scriptedBest->bestInputs),
                "loading custom target winner inputs");
        result.bestState = Require(winnerSandbox.AdvanceTicks(
                        static_cast<std::uint32_t>(
                                evaluationTimeMs /
                                kSearchTickDurationMs)),
                "reconstructing custom target winner");
        result.bestSnapshot = Require(
                winnerSandbox.CaptureState(),
                "capturing custom target winner");
        result.winnerSource = scriptedBest->winnerSource;
        result.winningIterationIndex =
                scriptedBest->winningIterationIndex;
        result.winningMutationCount = result.winnerSource ==
                        SearchWinnerSource::Mutation
                ? EffectiveInputChangeCount(
                          originalBaselineInputs,
                          scriptedBest->bestInputs)
                : 0u;
        result.bestScore = scriptedBest->bestScore;
        result.bestEvaluationTimeMs =
                scriptedBest->bestEvaluationTimeMs;
        result.bestEvaluationDescription =
                scriptedBest->bestEvaluationDescription;
        result.bestInputs = scriptedBest->bestInputs;
        result.objectiveScores = scriptedBest->objectiveScores;
        result.metricValues = scriptedBest->metricValues;
        aggregateImprovementCount = scriptedImprovementCount;
        lastImprovementElapsed =
                scriptedLastImprovementElapsed;
    } else if (((!aggregateBest ||
         betterShared(result, *aggregateBest)) ||
         aggregateImprovementCount == 0u) &&
        result.winnerSource == SearchWinnerSource::Mutation) {
        ++aggregateImprovementCount;
        lastImprovementElapsed =
                std::chrono::steady_clock::now() - started;
    }
    result.iterations = iterations;
    result.evaluatorCalls = evaluatorCalls;
    result.mutationImprovementCount =
            aggregateImprovementCount;
    result.totalMutationCount = totalMutationCount;
    result.elapsed = std::chrono::steady_clock::now() - started;
    result.lastImprovementElapsed = lastImprovementElapsed;

    CheckCancellation(control);
    if (control == nullptr || control->sampleBestTimeline) {
        ReportProgress(
                control, SearchProgressStage::FinalSamplingSetup, 0u, 0u);
        if (!timelineSampler) {
            timelineSampler = std::make_unique<TimelineSamplingRuntime>(
                    CloneTimelineSamplingRuntime(
                            sourceSandbox, request.simulationHorizonMs));
        }
        result.bestTimeline = SampleTimeline(
                *timelineSampler,
                result.bestInputs,
                control,
                true);
    }
    return result;
}

}  // namespace

void DropCachedGpuSandboxes(PhysicsBackend backend) {
    gSandboxCache.dropIf([backend](const SandboxCacheKey &key) { return std::get<2>(key) == backend; });
}

namespace {

struct PreparedSearch {
    const SearchAlgorithmRegistration *searchRegistration = nullptr;
    const EvaluationTargetRegistration *evaluationRegistration = nullptr;
    SearchRequest executionRequest;
};

// The request checked, its passes clamped to the search end.
PreparedSearch PrepareSearch(const SearchRequest &request,
                             const SearchRunControl *control) {
    const SearchAlgorithmRegistration *const searchRegistration =
            FindSearchAlgorithm(request.searchAlgorithm.id);
    const EvaluationTargetRegistration *const evaluationRegistration =
            FindEvaluationTarget(request.evaluationTarget.id);
    if (searchRegistration == nullptr) {
        throw std::invalid_argument("unknown search algorithm: " +
                                    request.searchAlgorithm.id);
    }
    if (request.modifiers.empty() && !(control != nullptr && control->iterationLimit == 0u)) {
        throw std::invalid_argument(
                "modifier pipeline must contain at least one pass");
    }
    if (evaluationRegistration == nullptr) {
        throw std::invalid_argument("unknown evaluation target: " +
                                    request.evaluationTarget.id);
    }
    if (request.simulationHorizonMs < kSearchTickDurationMs ||
        request.simulationHorizonMs > kMaximumSimulationHorizonMs ||
        request.simulationHorizonMs % kSearchTickDurationMs != 0u) {
        throw std::invalid_argument(
                "Simulation horizon must be between 10 and " +
                std::to_string(kMaximumSimulationHorizonMs) +
                " ms and aligned to 10 ms");
    }
    if (const auto error = searchRegistration->validateSettings(
                request.searchAlgorithm.settings, kSearchTickDurationMs)) {
        throw std::invalid_argument(*error);
    }
    if (const auto error = evaluationRegistration->validateSettings(
                request.evaluationTarget.settings, kSearchTickDurationMs)) {
        throw std::invalid_argument(*error);
    }
    std::int64_t earliestMutationTimeMs =
            request.modifiers.empty() ? kSearchTickDurationMs : std::numeric_limits<std::int64_t>::max();
    std::vector<OptionConfiguration> executionModifiers;
    executionModifiers.reserve(request.modifiers.size());
    for (const OptionConfiguration &modifier : request.modifiers) {
        const ModifierRegistration *const registration =
                FindModifier(modifier.id);
        if (registration == nullptr) {
            throw std::invalid_argument("unknown modifier: " + modifier.id);
        }
        if (const auto error = registration->validateSettings(
                    modifier.settings, kSearchTickDurationMs)) {
            throw std::invalid_argument(*error);
        }
        OptionSettings executionSettings =
                ClampInputWindowToSimulationHorizon(
                        modifier.settings,
                        kSearchTickDurationMs,
                        request.simulationHorizonMs);
        const std::unique_ptr<InputMutator> mutator = registration->create(
                executionSettings, kSearchTickDurationMs);
        earliestMutationTimeMs = std::min(
                earliestMutationTimeMs,
                mutator->EarliestMutationTimeMs());
        executionModifiers.push_back(
                {registration->id, std::move(executionSettings)});
    }
    const std::unique_ptr<IterationEvaluator> evaluator =
            evaluationRegistration->create(
                    request.evaluationTarget.settings,
                    kSearchTickDurationMs);
    const EvaluationPlan evaluationPlan = evaluator->Plan(
            request.simulationHorizonMs,
            earliestMutationTimeMs,
            kSearchTickDurationMs);
    if (evaluationPlan.startTimeMs < kSearchTickDurationMs ||
        (evaluationRegistration->id != kScriptedTargetEvaluationId &&
         evaluationRegistration->id != kCheckpointTimeEvaluationId &&
         evaluationRegistration->id != kTimeEvaluationId &&
         evaluationPlan.startTimeMs < earliestMutationTimeMs) ||
        evaluationPlan.endTimeMs < evaluationPlan.startTimeMs ||
        evaluationPlan.endTimeMs > request.simulationHorizonMs ||
        evaluationPlan.startTimeMs % kSearchTickDurationMs != 0 ||
        evaluationPlan.endTimeMs % kSearchTickDurationMs != 0) {
        throw std::invalid_argument(
                "evaluation plan [" +
                std::to_string(evaluationPlan.startTimeMs) + ", " +
                std::to_string(evaluationPlan.endTimeMs) +
                "] ms does not fit the Simulation horizon of " +
                std::to_string(request.simulationHorizonMs) + " ms");
    }

    SearchRequest executionRequest = request;
    executionRequest.modifiers = std::move(executionModifiers);
    return {searchRegistration, evaluationRegistration, std::move(executionRequest)};
}

}  // namespace

std::function<bool(const SearchLiveUpdate &, const SearchLiveUpdate &)> LiveImproves(const SearchRequest &request) {
    const EvaluationTargetRegistration *const registration = FindEvaluationTarget(request.evaluationTarget.id);
    if (registration == nullptr) throw std::invalid_argument("unknown evaluation target: " + request.evaluationTarget.id);
    std::shared_ptr<const IterationEvaluator> evaluator =
            registration->create(request.evaluationTarget.settings, kSearchTickDurationMs);
    return [evaluator](const SearchLiveUpdate &candidate, const SearchLiveUpdate &incumbent) {
        return ImprovesSearchResult(*evaluator, SampleOf(candidate), candidate.bestInputs.size(), SampleOf(incumbent),
                                    incumbent.bestInputs.size());
    };
}

SearchResult RunSearchOnDevices(const SearchRequest &request,
                                const std::vector<SearchDevice> &devices,
                                const DeviceSearchRunner &runOnDevice,
                                const SearchRunControl *control) {
    if (devices.empty()) throw std::invalid_argument("no GPU to search on");
    PreparedSearch prepared = PrepareSearch(request, control);
    return RunWorkerPool(prepared.executionRequest, *prepared.searchRegistration,
                         *prepared.evaluationRegistration, control, devices, &runOnDevice);
}

SearchResult RunSearch(const SearchRequest &request,
                       const SearchRunControl *control) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;

    PreparedSearch prepared = PrepareSearch(request, control);
    const SearchAlgorithmRegistration *const searchRegistration = prepared.searchRegistration;
    const EvaluationTargetRegistration *const evaluationRegistration =
            prepared.evaluationRegistration;
    const SearchRequest &executionRequest = prepared.executionRequest;

    if (request.backend == PhysicsBackend::MultiThreadedCpu &&
        ApproximateCpuThreads(request) == 0u) {
        return RunWorkerPool(
                executionRequest,
                *searchRegistration,
                *evaluationRegistration,
                control);
    }

    CheckCancellation(control);
    const ReplayIdentity identity{request.replayPath};
    // Approximate physics searches from an optimized CPU sandbox: the twin
    // imports its state, the bridge simulates on it.
    PhysicsSandboxOptions options = CanonicalOptions(
            request, request.approximatePhysics
                    ? ToForeverValidatorBackend(kAuxiliarySimulationBackend)
                    : ToForeverValidatorBackend(request.backend));
    if (control != nullptr && control->reuseLoadedSandbox) {
        const auto cached = CachedSandboxFor(request);
        std::lock_guard<std::mutex> guard(cached->lock);
        PrepareCachedSandbox(*cached, request, identity, options, control);
        ReportProgress(
                control,
                SearchProgressStage::ApplyingBaselineInputs,
                0u,
                0u);
        Require(
                cached->sandbox->ReplaceInputs(BuildBaselineOrThrow(
                        request,
                        cached->initialInputs)),
                "applying base input script");
        CheckCancellation(control);
        return RunLoadedSearch(
                executionRequest,
                cached->replay,
                identity,
                *cached->sandbox,
                *searchRegistration,
                *evaluationRegistration,
                control,
                &cached->finalSampler,
                &cached->winnerChecker);
    }

    ReportProgress(
            control, SearchProgressStage::OpeningPacksDirectory, 0u, 0u);
    AssetSource source = Require(
            OpenSearchPacks(request.packDirectory),
            "opening pack directory");
    CheckCancellation(control);
    ReportProgress(control, SearchProgressStage::ReadingScenario, 0u, 0u);
    AssetBytes replay = Require(
            ReadReplayFileUtf8(request.replayPath, identity),
            "reading replay");
    CheckCancellation(control);
    ReportProgress(
            control, SearchProgressStage::CreatingSimulation, 0u, 0u);
    PhysicsSandbox sandbox = Require(
            CreatePhysicsSandbox(std::move(source), options),
            "creating sandbox");
    CheckCancellation(control);
    ReportProgress(control, SearchProgressStage::LoadingScenario, 0u, 0u);
    Require(sandbox.LoadScenario({replay.data(), replay.size()}, identity),
            "loading scenario");
    const std::vector<PhysicsSandboxInputEvent> canonicalInputs = Require(
            sandbox.ReadInputs(), "reading canonical inputs");
    ReportProgress(
            control,
            SearchProgressStage::ApplyingBaselineInputs,
            0u,
            0u);
    Require(
            sandbox.ReplaceInputs(BuildBaselineOrThrow(
                    request,
                    canonicalInputs)),
            "applying base input script");
    CheckCancellation(control);
    return RunLoadedSearch(
            executionRequest,
            replay,
            identity,
            sandbox,
            *searchRegistration,
            *evaluationRegistration,
            control);
}

std::optional<SearchResult> EvaluateBaseline(const SearchRequest &request, const SearchRunControl *control) {
    auto baseline = request;
    baseline.backend = kAuxiliarySimulationBackend;
    baseline.parallelSampleCount = 1;
    baseline.calibrateCudaParallelSampleCount = false;
    baseline.searchAlgorithm = DefaultSearchAlgorithmConfiguration();
    baseline.modifiers.clear();
    SearchRunControl evaluation;
    evaluation.iterationLimit = 0;
    evaluation.sampleBestTimeline = false;
    evaluation.sampleImprovementTimelines = false;
    if (control != nullptr) {
        evaluation.cancellationRequested = control->cancellationRequested;
        evaluation.progressChanged = control->progressChanged;
        // (many checks of one map: it stays loaded between them)
        evaluation.reuseLoadedSandbox = control->reuseLoadedSandbox;
    }
    try {
        return RunSearch(baseline, &evaluation);
    } catch (const NoEligibleEvaluation &) {
        return std::nullopt;
    }
}

AttemptsPreview PreviewAttempts(const SearchRequest &request, std::size_t count, const SearchRunControl *control) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    const EvaluationTargetRegistration *const target = FindEvaluationTarget(request.evaluationTarget.id);
    if (target == nullptr) throw std::invalid_argument("unknown target: " + request.evaluationTarget.id);
    const ReplayIdentity identity{request.replayPath};
    const PhysicsSandboxOptions options = CanonicalOptions(request, SimulationBackend::OptimizedCpu);
    // a map the app has loaded already (a race view's), else loaded here
    std::optional<PhysicsSandbox> sandbox =
            CopyLoadedMap(request.packDirectory, request.replayPath, request.validationSeed);
    if (!sandbox || !sandbox->SetSimulationHorizonMs(request.simulationHorizonMs)) {
        AssetSource source = Require(OpenSearchPacks(request.packDirectory), "opening pack directory");
        const AssetBytes replay = Require(ReadReplayFileUtf8(request.replayPath, identity), "reading replay");
        sandbox.emplace(Require(CreatePhysicsSandbox(std::move(source), options), "creating sandbox"));
        Require(sandbox->LoadScenario({replay.data(), replay.size()}, identity), "loading scenario");
    }
    sandbox->SetRecordContactChecks(options.recordContactChecks);
    CheckCancellation(control);
    const PhysicsSandboxState start = Require(sandbox->CaptureState(), "capturing the start");
    const std::vector<PhysicsSandboxInputEvent> baseline =
            BuildBaselineOrThrow(request, Require(sandbox->ReadInputs(), "reading inputs"));
    std::vector<std::unique_ptr<InputMutator>> passes;
    for (const OptionConfiguration &modifier : request.modifiers) {
        const ModifierRegistration *const registration = FindModifier(modifier.id);
        if (registration == nullptr) throw std::invalid_argument("unknown pass: " + modifier.id);
        passes.push_back(registration->create(
                ClampInputWindowToSimulationHorizon(modifier.settings, kSearchTickDurationMs,
                                                    request.simulationHorizonMs),
                kSearchTickDurationMs));
    }
    const CompositeInputMutator mutator(std::move(passes));
    std::unique_ptr<IterationEvaluator> evaluator =
            target->create(request.evaluationTarget.settings, kSearchTickDurationMs);
    evaluator->BindScene(*sandbox);
    const std::int64_t earliest = request.modifiers.empty() ? 0 : mutator.EarliestMutationTimeMs();
    const EvaluationPlan plan = evaluator->Plan(request.simulationHorizonMs, earliest, kSearchTickDurationMs);
    const ConditionProgram *const condition = request.condition ? &*request.condition : nullptr;
    const ConditionExecutionContext at{};
    // the conditions' windowed rules: runs followed to the last window's end
    const bool windowed = condition != nullptr && condition->HasWindows();
    const std::int64_t runEnd = windowed ? std::max<std::int64_t>(plan.endTimeMs, condition->WindowsEndMs())
                                         : plan.endTimeMs;
    // a run from the state given to its end, scored from the plan's start
    const auto run = [&](PreviewedRun &into, PhysicsSandboxStateView state, ConditionWindowState windows) {
        std::optional<PhysicsSandboxStateView> previous;
        std::unique_ptr<IterationEvaluationSession> session = evaluator->CreateSession();
        const std::int64_t observeFrom = plan.startTimeMs - static_cast<std::int64_t>(kSearchTickDurationMs);
        while (static_cast<std::int64_t>(state.timeMs) < runEnd &&
               state.timeMs < request.simulationHorizonMs && !windows.failed) {
            CheckCancellation(control);
            const PhysicsSandboxStateView last = state;
            if (static_cast<std::int64_t>(state.timeMs) >= observeFrom) previous = state;
            state = Require(sandbox->AdvanceTicks(1u), "advancing a previewed run");
            into.positions.push_back({state.car.position.x, state.car.position.y, state.car.position.z});
            const bool counts = !windowed || condition->Tick(last, state, at, windows);
            if (!previous || session->IsComplete() || static_cast<std::int64_t>(state.timeMs) > plan.endTimeMs) continue;
            session->SetExecutionContext(at);
            const bool eligible = condition == nullptr || (windowed ? counts : condition->Evaluate(*previous, state, at));
            const std::optional<EvaluationSample> sample = eligible ? session->Observe(previous, state) : std::nullopt;
            if (sample && (!into.sample || evaluator->CompareAtEndOnly() || evaluator->IsBetter(*sample, *into.sample)))
                into.sample = sample;
            if (state.raceCompleted) break;
        }
        if (windowed && !condition->Met(windows)) into.sample.reset();
    };
    AttemptsPreview preview;
    // the base run, and the state the attempts branch from (the tick before
    // the earliest change)
    Require(sandbox->ReplaceInputs(baseline), "applying the base inputs");
    const std::int64_t branchMs = std::max<std::int64_t>(0, earliest - static_cast<std::int64_t>(kSearchTickDurationMs));
    PhysicsSandboxStateView state = Require(sandbox->ReadState(), "reading the start");
    std::vector<std::array<float, 3>> before;
    ConditionWindowState prefixWindows;   // (the base up to the branch, the same for every attempt)
    while (static_cast<std::int64_t>(state.timeMs) < branchMs) {
        CheckCancellation(control);
        const PhysicsSandboxStateView last = state;
        state = Require(sandbox->AdvanceTicks(1u), "advancing the base run");
        if (windowed) condition->Tick(last, state, at, prefixWindows);
        before.push_back({state.car.position.x, state.car.position.y, state.car.position.z});
    }
    const PhysicsSandboxState branch = Require(sandbox->CaptureState(), "capturing the branch");
    preview.base.positions = before;
    run(preview.base, state, prefixWindows);
    for (std::size_t index = 0u; index < count; ++index) {
        const MutationResult mutated = mutator.Mutate({baseline, index, 0u, kSearchTickDurationMs});
        Require(sandbox->RestoreState(branch), "restoring the branch");
        Require(sandbox->ReplaceInputs(mutated.inputs), "applying an attempt's inputs");
        PreviewedRun attempt;
        attempt.positions = before;
        run(attempt, Require(sandbox->ReadState(), "reading the branch"), prefixWindows);
        preview.attempts.push_back(std::move(attempt));
    }
    std::stable_sort(preview.attempts.begin(), preview.attempts.end(),
                     [&evaluator](const PreviewedRun &a, const PreviewedRun &b) {
                         if (!a.sample || !b.sample) return a.sample.has_value() && !b.sample;
                         return evaluator->IsBetter(*a.sample, *b.sample);
                     });
    Require(sandbox->RestoreState(start), "restoring the start");
    return preview;
}

std::optional<std::int64_t> EvaluationStartMs(
        const std::vector<OptionConfiguration> &modifiers,
        std::uint32_t simulationHorizonMs) {
    std::int64_t earliest = modifiers.empty()
            ? kSearchTickDurationMs
            : std::numeric_limits<std::int64_t>::max();
    try {
        for (const OptionConfiguration &modifier : modifiers) {
            const ModifierRegistration *const registration =
                    FindModifier(modifier.id);
            if (registration == nullptr ||
                registration->validateSettings(
                        modifier.settings, kSearchTickDurationMs)) {
                return std::nullopt;
            }
            const std::unique_ptr<InputMutator> mutator = registration->create(
                    ClampInputWindowToSimulationHorizon(
                            modifier.settings, kSearchTickDurationMs,
                            simulationHorizonMs),
                    kSearchTickDurationMs);
            earliest = std::min(earliest, mutator->EarliestMutationTimeMs());
        }
    } catch (const std::exception &) {
        return std::nullopt;
    }
    return std::max<std::int64_t>(
            kSearchTickDurationMs,
            std::min<std::int64_t>(earliest, simulationHorizonMs));
}

}  // namespace forevertas
