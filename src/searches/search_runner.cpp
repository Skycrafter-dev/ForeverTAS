#include "searches/idle_lease_cache.h"
#include "searches/search_runner.h"
#include "searches/exact_replay_inputs.h"
#include "searches/release_search_features.h"
#include "searches/loaded_maps.h"
#include "searches/ordered_cpu_admission.h"
#include "diagnostics/diagnostics_log.h"
#include "evaluators/scripted_target_evaluator.h"
#include "evaluators/distance_target_evaluator.h"
#include "evaluators/volume_entry_evaluator.h"

#include "input_timeline_time.h"
#include "mutations/composite_input_mutator.h"
#include "mutations/input_event_utils.h"
#include "mutations/modifier_utils.h"
#include "replay_file_io.h"
#include "searches/algorithm_registry.h"
#include "searches/cuda_search_configuration.h"
#include "searches/option_settings_utils.h"
#include "searches/pack_files.h"
#include "searches/search_thread.h"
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
    // The last run sampled, for the next one: it drives the same up to its
    // first other input. A state is kept every kKeptTimelineTicks.
    std::vector<forevervalidator::experimental::PhysicsSandboxInputEvent> lastInputs = {};
    std::vector<SearchTimelineFrame> lastFrames = {};
    std::vector<forevervalidator::experimental::PhysicsSandboxState> keptStates = {};
};

constexpr std::uint64_t kKeptTimelineTicks = 256u;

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
        std::uint64_t simulationHorizonMs,
        bool recordsContactChecks = false) {
    using namespace forevervalidator::experimental;
    if (simulationHorizonMs % kSearchTickDurationMs != 0u) {
        throw std::runtime_error(
                "Simulation horizon is not aligned to the search tick duration");
    }
    // (of a graphics card's map: at the race's start, with its inputs)
    PhysicsSandbox sandbox = Require(
            ClonePhysicsSandbox(source, ToForeverValidatorBackend(kAuxiliarySimulationBackend)),
            "cloning timeline-sampling sandbox");
    sandbox.SetRecordContactChecks(recordsContactChecks);   // (no frame shows them)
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
    std::vector<SearchTimelineFrame> frames;
    if (runtime.finalTickCount >= frames.max_size()) {
        throw std::length_error("timeline contains too many ticks");
    }
    frames.reserve(
            static_cast<std::size_t>(runtime.finalTickCount) + 1u);
    // (nothing is kept if this one does not get to its end)
    frames.swap(runtime.lastFrames);
    const std::vector<PhysicsSandboxInputEvent> lastInputs = std::exchange(runtime.lastInputs, {});
    std::vector<PhysicsSandboxState> keptStates = std::exchange(runtime.keptStates, {});
    std::size_t keptCount = 0u;
    if (!frames.empty()) {
        const auto [first, lastFirst] = std::mismatch(
                inputs.begin(), inputs.end(), lastInputs.begin(), lastInputs.end(), SameInputEvent);
        if (first == inputs.end() && lastFirst == lastInputs.end()) {
            runtime.lastInputs = lastInputs;
            runtime.keptStates = std::move(keptStates);
            runtime.lastFrames = frames;
            if (reportProgress) {
                ReportProgress(control, SearchProgressStage::FinalSampling,
                               runtime.finalTickCount, runtime.finalTickCount);
            }
            return frames;
        }
        // An input counts from the tick at its time on.
        std::int64_t changedMs = std::numeric_limits<std::int64_t>::max();
        if (first != inputs.end()) changedMs = first->timeMs;
        if (lastFirst != lastInputs.end()) changedMs = std::min<std::int64_t>(changedMs, lastFirst->timeMs);
        while (keptCount < keptStates.size() &&
               static_cast<std::int64_t>(keptStates[keptCount].View().timeMs) < changedMs)
            ++keptCount;
    }
    keptStates.erase(keptStates.begin() + static_cast<std::ptrdiff_t>(keptCount), keptStates.end());
    PhysicsSandboxStateView state = Require(
            runtime.sandbox.RestoreState(keptCount == 0u ? runtime.initialState : keptStates.back()),
            "restoring timeline-sampling initial state");
    Require(runtime.sandbox.ReplaceInputs(inputs),
            "replacing inputs for timeline sampling");
    frames.resize(static_cast<std::size_t>(keptCount * kKeptTimelineTicks));
    frames.push_back(ToTimelineFrame(state));
    if (reportProgress) {
        ReportProgress(control,
                       SearchProgressStage::FinalSampling,
                       0u,
                       runtime.finalTickCount);
    }

    for (std::uint64_t tick = keptCount * kKeptTimelineTicks + 1u;
         tick <= runtime.finalTickCount && !state.raceCompleted && !state.raceGivenUp;
         ++tick) {
        if (tick % 32u == 0u) CheckCancellation(control);
        Require(runtime.sandbox.AdvanceTicks(1u, state),
                "sampling run timeline");
        frames.push_back(ToTimelineFrame(state));
        if (tick % kKeptTimelineTicks == 0u && !state.raceCompleted && !state.raceGivenUp) {
            keptStates.push_back(Require(runtime.sandbox.CaptureState(), "keeping a sampled run's state"));
        }
        if (reportProgress &&
            (tick == runtime.finalTickCount || tick % 128u == 0u)) {
            ReportProgress(control,
                           SearchProgressStage::FinalSampling,
                           tick,
                           runtime.finalTickCount);
        }
    }
    runtime.lastInputs = inputs;
    runtime.lastFrames = frames;
    runtime.keptStates = std::move(keptStates);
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
            std::optional<std::int64_t> evaluationEndTimeLimitMs,
            std::optional<TimelineSamplingRuntime> *kept = nullptr)
        : request_(std::move(request)),
          replay_(std::move(replay)),
          identity_(std::move(identity)),
          evaluationEndTimeLimitMs_(evaluationEndTimeLimitMs),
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
                const bool conditionTimeline = windowed ||
                        (request_.condition && request_.condition->HasTemporalPredicates());
                ConditionWindowState windows;
                const bool cumulative = evaluator->CompareAtEndOnly();
                auto lastTick = static_cast<std::uint64_t>(task->tick);
                if (cumulative) {
                    auto endMs = evaluator->Plan(request_.simulationHorizonMs, 0, kSearchTickDurationMs).endTimeMs;
                    if (evaluationEndTimeLimitMs_)
                        endMs = std::min(endMs, *evaluationEndTimeLimitMs_);
                    lastTick = std::min(runtime->finalTickCount,
                                        static_cast<std::uint64_t>(endMs / kSearchTickDurationMs));
                }
                std::uint32_t stoppedTick = 0u;
                std::optional<forevervalidator::experimental::PhysicsSandboxState> claimedScoringSnapshot;
                // Nothing looks at the ticks before the target's.
                if (!conditionTimeline && view.timeMs == 0u &&
                    task->evaluationStartTimeMs > static_cast<std::int64_t>(kSearchTickDurationMs)) {
                    const auto unseen = static_cast<std::uint32_t>(std::min<std::uint64_t>(
                            lastTick, static_cast<std::uint64_t>(task->evaluationStartTimeMs - 1) / kSearchTickDurationMs));
                    const bool records = request_.evaluationTarget.id == kDistanceTargetEvaluationId;
                    runtime->sandbox.SetRecordContactChecks(false);
                    if (unseen != 0u) Require(runtime->sandbox.AdvanceTicks(unseen, view), "simulating optimized CPU winner");
                    runtime->sandbox.SetRecordContactChecks(records);
                    stoppedTick = unseen;
                    if (view.raceGivenUp || view.raceCompleted) {
                        Require(runtime->sandbox.RestoreState(runtime->initialState),
                                "restoring optimized CPU winner worker");
                        Require(runtime->sandbox.ReplaceInputs(task->inputs),
                                "replacing optimized CPU winner inputs");
                        view = Require(runtime->sandbox.ReadState(), "reading optimized CPU winner state");
                        stoppedTick = 0u;
                    }
                }
                std::optional<forevervalidator::experimental::PhysicsSandboxStateView> before(std::in_place);
                for (std::uint32_t simulatedTick = stoppedTick + 1u;
                     simulatedTick <= lastTick; ++simulatedTick) {
                    std::swap(*before, view);
                    const auto &previous = *before;
                    Require(runtime->sandbox.AdvanceTicks(1u, view),
                            "simulating optimized CPU winner");
                    stoppedTick = simulatedTick;
                    if (view.raceGivenUp) break;  // this tick and all later ones count for nothing
                    const bool counts = !conditionTimeline || request_.condition->Tick(previous, view, task->context, windows);
                    if (static_cast<std::int64_t>(view.timeMs) >=
                        task->evaluationStartTimeMs) {
                        session->SetExecutionContext(task->context);
                        const bool eligible = !request_.condition ||
                                (conditionTimeline ? counts
                                                   : request_.condition->Evaluate(previous, view, task->context));
                        if (!eligible) session->ObserveRejectedTick(previous, view);
                        if (auto sample = eligible
                                    ? session->Observe(before, view)
                                    : std::nullopt;
                            sample) {
                            evaluation = std::move(sample);
                        }
                        if (cumulative && simulatedTick == task->tick && evaluation &&
                            evaluation->timeMs == static_cast<double>(view.timeMs)) {
                            claimedScoringSnapshot = Require(runtime->sandbox.CaptureState(),
                                                             "capturing claimed scoring tick");
                        }
                    }
                    // (a race that ends before the target's first tick goes on to it, as in the search itself)
                    const bool ended = view.raceCompleted &&
                            static_cast<std::int64_t>(view.timeMs) >= task->evaluationStartTimeMs;
                    if (cumulative && (ended || windows.failed)) break;
                }
                const bool claimedTickMatches = claimedScoringSnapshot && evaluation &&
                        evaluation->timeMs == static_cast<double>(claimedScoringSnapshot->View().timeMs);
                auto snapshot = claimedTickMatches
                        ? std::move(*claimedScoringSnapshot)
                        : Require(runtime->sandbox.CaptureState(), "capturing reference winner state");
                if (windowed) {
                    auto after = view;
                    while (!windows.failed && !after.raceCompleted && !after.raceGivenUp &&
                           static_cast<std::int64_t>(after.timeMs) < request_.condition->WindowsEndMs() &&
                           after.timeMs < request_.simulationHorizonMs) {
                        const auto previous = after;
                        after = Require(runtime->sandbox.AdvanceTicks(1u), "simulating optimized CPU winner");
                        if (after.raceGivenUp) break;
                        request_.condition->Tick(previous, after, task->context, windows);
                    }
                    if (!request_.condition->Met(windows)) evaluation.reset();
                }
                if (cumulative) {
                    // Evaluate each objective over the whole window, but
                    // report the pose of the earliest primary optimum.
                    if (evaluation && evaluation->timeMs != static_cast<double>(snapshot.View().timeMs)) {
                        Require(runtime->sandbox.RestoreState(runtime->initialState),
                                "restoring before the exact scoring tick");
                        Require(runtime->sandbox.ReplaceInputs(task->inputs),
                                "applying exact scoring inputs");
                        const auto tick = static_cast<std::uint32_t>(evaluation->timeMs / kSearchTickDurationMs);
                        const auto scoring = Require(runtime->sandbox.AdvanceTicks(tick),
                                                     "replaying the exact scoring tick");
                        if (static_cast<double>(scoring.timeMs) != evaluation->timeMs)
                            throw std::runtime_error("winner did not reproduce its scoring time");
                        snapshot = Require(runtime->sandbox.CaptureState(), "capturing exact scoring tick");
                    }
                    view = snapshot.View();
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
    std::optional<std::int64_t> evaluationEndTimeLimitMs_;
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

    // Everything loaded, all of one file: at once or not at all, so a load
    // that failed leaves nothing for the next search.
    void Keep(forevervalidator::experimental::PhysicsSandbox loaded,
              forevervalidator::AssetBytes loadedReplay) {
        auto state = Require(loaded.CaptureState(), "capturing cached initial state");
        auto inputs = Require(loaded.ReadInputs(), "reading cached initial inputs");
        Forget();
        initialState.emplace(std::move(state));
        initialInputs = std::move(inputs);
        replay = std::move(loadedReplay);
        sandbox.emplace(std::move(loaded));
    }
    void Forget() {
        winnerChecker.reset();
        finalSampler.reset();
        initialInputs.clear();
        initialState.reset();
        sandbox.reset();
        replay.clear();
    }
};

// A cache lease is returned exactly once when its active search ends, also on
// cancellation and exceptions. The most recent two idle simulations stay warm.
using SandboxCacheKey = std::tuple<std::string, std::string, PhysicsBackend, std::uint32_t,
                                   std::optional<std::uint32_t>>;
IdleLeaseCache<SandboxCacheKey, CachedSearchSandbox> gSandboxCache(2);

auto CachedSandboxFor(const SearchRequest &request) {
    return gSandboxCache.acquire({request.packDirectory, request.replayPath, request.backend,
                                  request.simulationHorizonMs, request.validationSeed});
}

// The device and the setup (all but the seeds, which change from one
// restart to the next): what decides a GPU batch size's speed and memory.
std::string CalibrationKey(const SearchRequest &request) {
    std::string key = std::to_string(static_cast<int>(request.backend)) + '\n' + request.packDirectory + '\n' +
            request.replayPath + '\n' + std::to_string(request.simulationHorizonMs) +
            (request.condition ? " condition" : "");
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
// race's start with the replay's inputs: loaded the first time and when the
// file changed since, restored after.
void PrepareCachedSandbox(CachedSearchSandbox &cached,
                          const SearchRequest &request,
                          const forevervalidator::ReplayIdentity &identity,
                          const forevervalidator::experimental::PhysicsSandboxOptions &options,
                          const SearchRunControl *control) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    CheckCancellation(control);
    // The file as it is now. One that can't be read leaves a loaded map as
    // it is, and fails below when there is none.
    std::optional<AssetBytes> onDisk;
    if (auto read = ReadReplayFileUtf8(request.replayPath, identity)) onDisk.emplace(std::move(read).Value());
    if (cached.sandbox && onDisk && *onDisk != cached.replay) {
        diagnostics::Log("search: the map's file changed since it was loaded: loading it again");
        cached.Forget();
    }
    bool restored = false;
    if (cached.sandbox) {
        ReportProgress(control, SearchProgressStage::RestoringSimulation, 0u, 0u);
        Require(cached.sandbox->RestoreState(*cached.initialState), "restoring cached initial state");
        Require(cached.sandbox->ReplaceInputs(cached.initialInputs), "restoring cached initial inputs");
        restored = true;
    }
    if (!restored && onDisk && options.backend != SimulationBackend::Vulkan &&
        options.tickDurationMs == kSearchTickDurationMs) {
        // a map the app has loaded already (a race view's): copied, to the
        // graphics card for its searches
        std::optional<PhysicsSandbox> copy =
                CopyLoadedMap(request.packDirectory, request.replayPath, request.validationSeed, *onDisk);
        if (copy && copy->SetSimulationHorizonMs(request.simulationHorizonMs)) {
            ReportProgress(control, SearchProgressStage::RestoringSimulation, 0u, 0u);
            if (options.backend != SimulationBackend::OptimizedCpu)
                copy = Require(ClonePhysicsSandbox(*copy, options.backend), "copying the loaded map to the graphics card");
            cached.Keep(std::move(*copy), std::move(*onDisk));
            diagnostics::Log("search: the map is copied from the one the race view loaded");
            restored = true;
        }
    }
    if (!restored) {
        ReportProgress(control, SearchProgressStage::OpeningPacksDirectory, 0u, 0u);
        AssetSource source = Require(OpenSearchPacks(request.packDirectory),
                                     "opening cached pack directory");
        ReportProgress(control, SearchProgressStage::ReadingScenario, 0u, 0u);
        AssetBytes replay = onDisk ? std::move(*onDisk)
                : Require(ReadReplayFileUtf8(request.replayPath, identity), "reading cached replay");
        ReportProgress(control, SearchProgressStage::CreatingSimulation, 0u, 0u);
        PhysicsSandbox sandbox = Require(CreatePhysicsSandbox(std::move(source), options),
                                         "creating cached sandbox");
        ReportProgress(control, SearchProgressStage::LoadingScenario, 0u, 0u);
        Require(sandbox.LoadScenario({replay.data(), replay.size()}, identity),
                "loading scenario into cached sandbox");
        cached.Keep(std::move(sandbox), std::move(replay));
    }
    // (a copy of the race view's map, or one cached for another target; the
    // kept runtimes too: the winners' check scores as the search does)
    cached.sandbox->SetRecordContactChecks(options.recordContactChecks);
    if (cached.finalSampler) cached.finalSampler->sandbox.SetRecordContactChecks(options.recordContactChecks);
    if (cached.winnerChecker) cached.winnerChecker->sandbox.SetRecordContactChecks(options.recordContactChecks);
}

void CheckMutationAvailability(
        const SearchRequest &request,
        const std::vector<SandboxInputEvent> &inputs,
        const SearchRunControl *control) {
    if (control != nullptr && control->iterationLimit == 0u)
        return;  // A base-only measurement does not need a viable pass.
    bool hasDeletion = false;
    bool hasChannels = false;
    for (const auto &pass : request.modifiers) {
        if (pass.id != kInputInsertionModifierId && pass.id != kInputDeletionModifierId)
            return;  // A different enabled pass may make useful changes.
        const auto channel = [&](const char *enabled, const char *maximum) {
            return ParseBoolean(pass.settings.at(enabled)).value_or(false) &&
                    ParseUnsignedDecimal32(pass.settings.at(maximum)).value_or(0u) > 0u;
        };
        const bool steer = channel("steerEnabled", "steerMaxCount");
        const bool accelerate = channel("accelerateEnabled", "accelerateMaxCount");
        const bool brake = channel("brakeEnabled", "brakeMaxCount");
        if (!(steer || accelerate || brake))
            continue;
        hasChannels = true;
        if (pass.id == kInputInsertionModifierId)
            return;  // A later deletion can act on its new events.
        hasDeletion = true;
        const auto window = ParseModifierWindow(pass.settings);
        if (!window)
            return;  // Configuration validation reports the malformed setting.
        if (std::any_of(inputs.begin(), inputs.end(), [&](const auto &event) {
                return event.timeMs >= window->minimumTimeMs && event.timeMs <= window->maximumTimeMs &&
                        ((steer && IsSteerAction(event.action)) ||
                         (accelerate && IsAccelerateAction(event.action)) ||
                         (brake && IsBrakeAction(event.action)));
            })) {
            return;
        }
    }
    if (hasDeletion) {
        throw std::invalid_argument(
                "No inputs to remove in the enabled passes' time windows. "
                "Widen a window or choose another input type.");
    }
    if (!hasChannels && !request.modifiers.empty()) {
        throw std::invalid_argument(
                "The enabled passes cannot change any inputs. "
                "Enable an input type and set its maximum count above zero.");
    }
}

void CheckStuntsMap(const SearchRequest &request,
                    const forevervalidator::experimental::PhysicsSandbox &sandbox) {
    if (RequestUsesStuntPoints(request) &&
        !Require(sandbox.ReadState(), "reading race mode").stuntsScore) {
        throw std::invalid_argument(
                "Stunt points (race.stunts / car.points) are unavailable: this is not a Stunts map.");
    }
}

void CheckMapFingerprint(
        const SearchRequest &request,
        const forevervalidator::experimental::PhysicsSandbox &sandbox) {
    if (!request.mapFingerprint) return;
    if (Require(sandbox.ReadScene(), "reading the map").raceRules.mapFingerprint !=
        *request.mapFingerprint) {
        throw std::runtime_error("this computer builds another map from this replay");
    }
}

const ConditionProgram *PrepareConditionGeometry(
        const SearchRequest &request, const forevervalidator::experimental::PhysicsSandbox &sandbox,
        std::optional<ConditionProgram> &bound) {
    if (!request.condition) return nullptr;
    if (!request.condition->UsesCarTriggerDistance()) return &*request.condition;
    const auto scene = Require(sandbox.ReadScene(), "reading the map's checkpoint and finish geometry");
    bound = request.condition;
    bound->BindCarTriggerDistances(CarTriggerDistances::Prepare(scene));
    return &*bound;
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
    CheckMapFingerprint(request, sandbox);
    CheckStuntsMap(request, sandbox);
    std::optional<ConditionProgram> boundCondition;
    const ConditionProgram *condition = PrepareConditionGeometry(request, sandbox, boundCondition);
    CheckMutationAvailability(request, Require(sandbox.ReadInputs(), "reading the search input window"), control);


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
#if FOREVERVALIDATOR_HAS_CUDA || FOREVERVALIDATOR_HAS_HIP
    if (IsGpuBackend(request.backend)) {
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
    // Whether the runs that only the exact CPU engine makes can be made on
    // copies of the search's map.
    [[maybe_unused]] const auto isAtStart = [&] {
        return sandbox.Backend() != forevervalidator::SimulationBackend::Vulkan &&
                Require(sandbox.ReadState(), "reading the search's start").timeMs == 0u;
    };
#if FOREVERVALIDATOR_HAS_CUDA || FOREVERVALIDATOR_HAS_HIP
    std::optional<TimelineSamplingRuntime> ownWinnerChecker;
    std::unique_ptr<OptimizedCpuWinnerWorker> cudaWinnerWorker;
    if (IsGpuBackend(request.backend)) {
        SearchRequest winnerRequest = request;
        // Exact certification must use the same immutable map geometry
        // as the search's conditions, including any temporal rules.
        if (boundCondition) winnerRequest.condition = *boundCondition;
        std::optional<TimelineSamplingRuntime> &winnerChecker =
                keptWinnerChecker != nullptr ? *keptWinnerChecker : ownWinnerChecker;
        if (!winnerChecker && isAtStart()) {
            winnerChecker.emplace(CloneTimelineSamplingRuntime(
                    sandbox, request.simulationHorizonMs,
                    request.evaluationTarget.id == kDistanceTargetEvaluationId));
        }
        cudaWinnerWorker = std::make_unique<OptimizedCpuWinnerWorker>(
                std::move(winnerRequest), replay, identity,
                control ? control->evaluationEndTimeLimitMs : std::nullopt, &winnerChecker);
    }
#endif
    const bool samplesImprovements =
            control != nullptr && control->liveChanged && control->sampleImprovementTimelines;
    const bool samplesBest = control == nullptr || control->sampleBestTimeline;
    if ((samplesImprovements || samplesBest) && !improvementSampler && isAtStart()) {
        improvementSampler.emplace(CloneTimelineSamplingRuntime(sandbox, request.simulationHorizonMs));
    }
    if (samplesImprovements) {
        instrumentedControl = *control;
        const auto downstreamLiveChanged = control->liveChanged;
#if FOREVERVALIDATOR_HAS_CUDA || FOREVERVALIDATOR_HAS_HIP
        const bool asynchronousCpuSampling =
                IsGpuBackend(request.backend) &&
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
                            &improvementSampler);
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
                    request.parallelSampleCount,
                    request.calibrateCudaParallelSampleCount,
                    cudaModifiers.empty() ? nullptr : &cudaModifiers,
                    cudaEvaluator ? &*cudaEvaluator : nullptr,
#if FOREVERVALIDATOR_HAS_CUDA || FOREVERVALIDATOR_HAS_HIP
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
                    condition,
                    searchStartedTimeSeconds,
                    CalibrationKey(request)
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
    if (samplesBest) {
        result.bestTimeline = SampleBestTimeline(
                request, replay, identity, result.bestInputs, control, &improvementSampler);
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

// A pool worker's thread, just below normal priority: a search that keeps
// every core busy (or more threads than cores) never takes the CPU from the
// window, the system or the game; on an idle computer it loses nothing.
class SearchWorkerThread : public SearchThread {
public:
    explicit SearchWorkerThread(std::function<void()> body)
        : SearchThread([body = std::move(body)] {
              LowerPriority();
              body();
          }) {}

private:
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
};

struct CpuWorkerState {
    std::optional<SearchStatisticsUpdate> statistics;
    std::optional<SearchLiveUpdate> live;
    std::optional<SearchResult> result;
    // it ended without a run the target or the conditions accept: the search
    // has the other workers' bests
    std::optional<AttemptWindowCounts> emptyShard;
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

    CheckMutationAvailability(request, originalBaselineInputs, control);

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
    const bool causal = request.condition && request.condition->UsesLastImprovementState();
    if (causal && control && (control->claimIterations || control->iterationIndexStride != 1u ||
                              control->leaseOrderedCpuAttempt))
        throw std::invalid_argument("Last-improvement car fields require one authoritative candidate sequence.");
    const bool autoPromoteBest = *ParseBoolean(
            request.searchAlgorithm.settings.at(
                    "autoPromoteBest"));
    // Improvements collected before the base changes (attempt_collections.h).
    const AttemptCollections collections{
            autoPromoteBest ? *ParseCollectAttempts(request.searchAlgorithm.settings) : 0u};
    std::optional<OrderedCpuAdmission> ordered;
    if (causal) ordered.emplace(
            control ? control->iterationIndexOffset : 0u,
            gpu ? 1u : workerCount * 2u, control ? control->iterationLimit : std::nullopt, collections);
    std::vector<bool> orderedReady(workerCount, false);
    std::uint32_t orderedReadyCount = 0u;
    struct OrderedPublication {
        SearchLiveUpdate row;
        std::optional<OrderedCpuAttempt> under;
        std::uint64_t improvements;
    };
    std::deque<OrderedPublication> orderedPublications;
    std::optional<SearchLiveUpdate> orderedSeed;
    const auto sameReadings = [](const SearchLiveUpdate &a, const SearchLiveUpdate &b) {
        if (!a.orderedReadings || !b.orderedReadings) return false;
        return std::equal(a.orderedReadings->begin(), a.orderedReadings->end(),
                          b.orderedReadings->begin(), b.orderedReadings->end(),
                          [](const auto &left, const auto &right) {
            return left.source == right.source && left.value.vector == right.value.vector &&
                   left.value.x == right.value.x && left.value.y == right.value.y && left.value.z == right.value.z;
        });
    };
    const auto certifyOrdered = [&](const SearchLiveUpdate &row, const std::optional<OrderedCpuAttempt> &lease) {
        auto check = Require(ClonePhysicsSandbox(sourceSandbox), "cloning ordered scoring cross-check");
        Require(check.ReplaceInputs(row.bestInputs), "loading ordered scoring inputs");
        SearchRunControl verification;
        verification.iterationLimit = 0u;
        verification.verifyOrderedAttempt = lease;
        verification.sampleBestTimeline = false;
        verification.sampleImprovementTimelines = false;
        if (control) {
            verification.cancellationRequested = control->cancellationRequested;
            verification.evaluationEndTimeLimitMs = control->evaluationEndTimeLimitMs;
        }
        const SearchResult confirmed = RunLoadedSearch(
                sourceRequest, replay, identity, check, searchRegistration, evaluationRegistration, &verification);
        SearchLiveUpdate exact;
        exact.orderedReadings = std::make_shared<const std::vector<NativeConditionReading>>(
                request.condition->ReadLastImprovementState(confirmed.bestState));
        if (confirmed.bestScore != row.bestScore || confirmed.bestEvaluationTimeMs != row.bestEvaluationTimeMs ||
            confirmed.bestState.timeMs != row.bestState.timeMs || confirmed.objectiveScores != row.objectiveScores ||
            confirmed.metricValues != row.metricValues || !sameReadings(exact, row))
            throw std::runtime_error("ordered winner disagrees with exact replay under its original reference");
        return confirmed;
    };
    const auto systemSeconds = [] {
        return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
    };
    const double baselineAcceptedAt = causal ? systemSeconds() : 0.0;
    const bool attemptWindowPool = !causal && request.condition &&
            request.condition->WindowsUseAttemptContext();
    const bool scripted = causal || (request.evaluationTarget.id ==
                    kScriptedTargetEvaluationId &&
            !gpu && !(control != nullptr && control->claimIterations));
    std::optional<SearchLiveUpdate> scriptedBest;
    std::map<std::uint64_t, std::optional<SearchLiveUpdate>>
            scriptedPending;
    // the IDs this pool's attempts have, of the share it was given
    const auto scriptedStride = control
            ? std::max<std::uint64_t>(1u,control->iterationIndexStride) : 1u;
    std::uint64_t scriptedNextIteration = control ? control->iterationIndexOffset : 0u;
    bool scriptedIdsExhausted = false;
    // Its workers take them from one sequence, one at a time: the ranking
    // waits for the attempts being run now, not for the slowest thread's share.
    std::mutex scriptedClaimMutex;
    std::uint64_t scriptedNextClaim = scriptedNextIteration;
    bool scriptedClaimsExhausted = false;
    const auto claimScripted = [&](std::uint32_t count) {
        std::lock_guard<std::mutex> guard(scriptedClaimMutex);
        if (count != 1u) throw std::logic_error("a ranked attempt takes its ID alone");
        if (scriptedClaimsExhausted) throw std::overflow_error("iteration sequence exhausted");
        const std::uint64_t id = scriptedNextClaim;
        if (scriptedStride > std::numeric_limits<std::uint64_t>::max() - id) scriptedClaimsExhausted = true;
        else scriptedNextClaim += scriptedStride;
        return id;
    };
    if (attemptWindowPool && control && !control->claimIterations) {
        const auto max=std::numeric_limits<std::uint64_t>::max();
        const auto first=control->iterationIndexOffset;
        if (workerCount > max/scriptedStride || workerCount-1u > (max-first)/scriptedStride ||
            (control->iterationLimit && *control->iterationLimit &&
             (first==max || *control->iterationLimit-1u > (max-first-1u)/scriptedStride)))
            throw std::invalid_argument("attempt-window share exhausts candidate IDs");
    }
    std::uint64_t scriptedImprovementCount = 0u;
    std::optional<std::chrono::steady_clock::duration>
            scriptedLastImprovementElapsed;
    bool scriptedBaselineSeen = false;
    // A finite, non-promoting Basic comparison must cover the same fixed
    // prefix on any mix of devices. Queue blocks are still used for open-ended
    // searches, where fixed shards would strand work on a slower device.
    const bool fixedFamilyShards = gpu && !causal && (attemptWindowPool || !autoPromoteBest) && control &&
            control->iterationLimit && !control->claimIterations && control->iterationIndexStride == 1u &&
            (request.searchAlgorithm.id == kBasicBruteForceSearchId || attemptWindowPool) && RequestUsesExtendedSearchFamily(request);
    if (fixedFamilyShards &&
        *control->iterationLimit > std::numeric_limits<std::uint64_t>::max() - control->iterationIndexOffset)
        throw std::invalid_argument("bounded device search exhausts candidate IDs");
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
        // (last-improvement conditions: every worker makes the same kind of
        // attempt, or their number would change the result)
        flatWorkerCount = gpu || causal ? 0u : treeSettings->flatWorkerCount;
        migrationSeconds = collections.On() ? 0u : treeSettings->migrationSeconds;
    }
    // GPU workers take their candidates from one sequence, a batch at a time.
    std::atomic<std::uint64_t> nextGpuIteration{
            attemptWindowPool && control ? control->iterationIndexOffset : 0u};
    // the first GPU device's own stages (loading, calibrating) show until the
    // search's first result: a remote one's take seconds
    std::atomic_bool deviceStagesShown{gpu};
    std::optional<EvaluationSample> promotedEvaluation;
    std::atomic<std::uint64_t> promotedRevision{0u};   // (raised with the two)
    std::optional<SearchLiveUpdate> sharedBest;   // the search's best so far (devices of other machines learn it)
    std::vector<SandboxInputEvent> promotedInputs;
    std::uint64_t revision = 0u;
    std::size_t finishedWorkerCount = 0u;
    // This computer's threads change their base together. (Devices, and a
    // share of a larger search, take the search's best at their own next
    // collection: their speeds differ too much to wait.)
    std::optional<CollectingThreads> collecting;
    if (collections.On() && !gpu && !causal && !(control != nullptr && control->claimIterations)) {
        collecting.emplace(workerCount, [&](const std::vector<std::optional<SearchLiveUpdate>> &bests)
                                                -> std::optional<std::vector<SandboxInputEvent>> {
            if (control != nullptr && control->promotedBaselineInputs) {
                if (auto shared = control->promotedBaselineInputs()) return shared;
            }
            if (scripted) {
                std::lock_guard<std::mutex> guard(stateMutex);
                if (!scriptedBest || scriptedBest->winnerSource != SearchWinnerSource::Mutation) return std::nullopt;
                return scriptedBest->bestInputs;
            }
            const SearchLiveUpdate *chosen = nullptr;
            for (const std::optional<SearchLiveUpdate> &best : bests) {
                if (best && best->winnerSource == SearchWinnerSource::Mutation &&
                    (chosen == nullptr || preferShared(*best, *chosen)))
                    chosen = &*best;
            }
            if (chosen == nullptr) return std::nullopt;
            return chosen->bestInputs;
        });
    }
    std::vector<SearchWorkerThread> workers;
    workers.reserve(workerCount);
    try {
        for (std::uint32_t workerIndex = 0u;
             workerIndex < workerCount;
             ++workerIndex) {
            workers.emplace_back([&, workerIndex]() {
                std::optional<AttemptWindowCounts> emptyShard;
                try {
                    SearchRequest workerRequest = request;
                    if (gpu) {
                        const SearchDevice &device = gpuDevices[workerIndex];
                        workerRequest.backend = device.backend;
                        workerRequest.parallelSampleCount = device.parallelSampleCount;
                        workerRequest.calibrateCudaParallelSampleCount = device.calibrate;
                        workerRequest.remoteDevice = device.remote;
                        if (causal) {
                            workerRequest.parallelSampleCount = 1u;
                            workerRequest.calibrateCudaParallelSampleCount = false;
                            if (!IsGpuBackend(workerRequest.backend)) {
                                workerRequest.backend = PhysicsBackend::OptimizedCpu;
                            }
                        }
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
                    // The threads ask these one at a time, thousands of
                    // times a second each: a thread asks again after a
                    // millisecond, until then the last answer holds.
                    // Devices ask rarely, and from several threads.
                    const auto askedSparsely = [&, gpu](const std::function<bool()> &upstream) {
                        struct Asked {
                            std::atomic<std::chrono::steady_clock::rep> at{0};
                            std::atomic<bool> answer{false};
                        };
                        return [&, gpu, upstream, asked = std::make_shared<Asked>()] {
                            if (internalCancellation.load(std::memory_order_relaxed)) return true;
                            if (!upstream) return false;
                            const auto now = std::chrono::steady_clock::now().time_since_epoch();
                            const std::chrono::steady_clock::duration last(
                                    asked->at.load(std::memory_order_relaxed));
                            if (!gpu && last.count() != 0 && now - last < std::chrono::milliseconds(1)) {
                                return asked->answer.load(std::memory_order_relaxed);
                            }
                            std::lock_guard<std::mutex> guard(upstreamControlMutex);
                            const bool answer = upstream();
                            asked->answer.store(answer, std::memory_order_relaxed);
                            asked->at.store(now.count(), std::memory_order_relaxed);
                            return answer;
                        };
                    };
                    workerControl.stopRequested = askedSparsely(workerControl.stopRequested);
                    workerControl.cancellationRequested = askedSparsely(workerControl.cancellationRequested);
                    const auto upstreamBegin =
                            workerControl.beginIteration;
                    workerControl.beginIteration =
                            [&, upstreamBegin]() {
                                if (!upstreamBegin) return true;
                                std::lock_guard<std::mutex> guard(
                                        upstreamControlMutex);
                                return upstreamBegin();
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
                                    ++promotedRevision;
                                }
                                states[workerIndex].live = live;
                                ++revision;
                                stateChanged.notify_one();
                            };
                    std::optional<OrderedCpuAttempt> activeLease;
                    if (!gpu && causal) {
                        // (its own lease: a later one has another ID or epoch)
                        workerControl.mayBecomeBest =
                                [&](const EvaluationSample &sample, std::size_t inputCount) {
                                    if (!activeLease || !activeLease->accepted) return true;
                                    std::lock_guard<std::mutex> guard(evaluatorMutex);
                                    return BetterEvaluation(
                                            *evaluator, sample, inputCount, SampleOf(*activeLease->accepted),
                                            activeLease->accepted->bestInputs.size());
                                };
                    } else if (scripted) {
                        // What replaces the best is better at some objective
                        // and worse at none: what does not beat the best now
                        // does not beat a later one.
                        workerControl.mayBecomeBest =
                                [&](const EvaluationSample &sample, std::size_t inputCount) {
                                    std::lock_guard<std::mutex> guard(stateMutex);
                                    if (!scriptedBaselineSeen || !scriptedBest) return true;
                                    std::lock_guard<std::mutex> evaluatorGuard(evaluatorMutex);
                                    return BetterEvaluation(
                                            *evaluator, sample, inputCount, SampleOf(*scriptedBest),
                                            scriptedBest->bestInputs.size());
                                };
                    }
                    if (causal) {
                        workerControl.leaseOrderedCpuAttempt = [&]() -> std::optional<OrderedCpuAttempt> {
                            for (;;) {
                                // User control may call other callbacks. Never
                                // invoke it while holding the admission lock.
                                if (workerControl.stopRequested() || workerControl.cancellationRequested())
                                    return std::nullopt;
                                std::unique_lock<std::mutex> lock(stateMutex);
                                if (ordered->Finished()) return std::nullopt;
                                // A mixed pool begins once its devices have actually
                                // scored base. Hand each its first ID before letting the
                                // first ready worker keep the device occupied.
                                const auto admitted = ordered->Admitted();
                                if (!gpu || (orderedReadyCount == workerCount && orderedPublications.size() < 32u &&
                                             (admitted >= workerCount || admitted == workerIndex))) {
                                    if (auto lease = ordered->TryLease()) {
                                        activeLease = *lease;
                                        return lease;
                                    }
                                }
                                stateChanged.wait_for(lock, std::chrono::milliseconds(20));
                            }
                        };
                        workerControl.attemptCompleted =
                                [&, workerIndex](std::optional<std::uint64_t> index,
                                                 std::optional<SearchLiveUpdate> attempt) {
                                    std::lock_guard<std::mutex> guard(stateMutex);
                                    if (!index) {
                                        if (orderedReady[workerIndex])
                                            throw std::logic_error("ordered device submitted its seed twice");
                                        if (gpu) {
                                            if (!attempt || !attempt->orderedReadings)
                                                throw std::runtime_error("ordered device found no usable base reference");
                                            if (!orderedSeed) orderedSeed = attempt;
                                            else if (orderedSeed->bestScore != attempt->bestScore ||
                                                     orderedSeed->bestEvaluationTimeMs != attempt->bestEvaluationTimeMs ||
                                                     orderedSeed->bestState.timeMs != attempt->bestState.timeMs ||
                                                     orderedSeed->objectiveScores != attempt->objectiveScores ||
                                                     orderedSeed->metricValues != attempt->metricValues ||
                                                     !std::equal(orderedSeed->bestInputs.begin(), orderedSeed->bestInputs.end(),
                                                                 attempt->bestInputs.begin(), attempt->bestInputs.end(), SameInputEvent) ||
                                                     !sameReadings(*orderedSeed, *attempt))
                                                throw std::runtime_error("ordered device baseline disagrees across devices");
                                        }
                                        if (workerIndex == 0u) {
                                            ordered->Seed(std::move(attempt), baselineAcceptedAt);
                                            if (ordered->Accepted()) {
                                                scriptedBest = *ordered->Accepted();
                                                if (gpu && control && control->liveChanged)
                                                    orderedPublications.push_back({*scriptedBest, std::nullopt, 0u});
                                            }
                                        }
                                        orderedReady[workerIndex] = true;
                                        ++orderedReadyCount;
                                    } else {
                                        if (!activeLease || activeLease->id != *index)
                                            throw std::logic_error("ordered CPU worker returned a row without its lease");
                                        if (ordered->Complete(*activeLease, std::move(attempt), betterShared,
                                                              systemSeconds())) {
                                            scriptedBest = *ordered->Accepted();
                                            scriptedImprovementCount = ordered->Improvements();
                                            scriptedLastImprovementElapsed = std::chrono::steady_clock::now() - started;
                                            if (gpu && control && control->liveChanged)
                                                orderedPublications.push_back({*scriptedBest, ordered->AcceptedUnder(),
                                                                               scriptedImprovementCount});
                                        }
                                        activeLease.reset();
                                    }
                                    ++revision;
                                    stateChanged.notify_all();
                                };
                    } else if (scripted) {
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
                                    while (scriptedBaselineSeen && !scriptedIdsExhausted) {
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
                                                ++promotedRevision;
                                            }
                                        }
                                        scriptedPending.erase(pending);
                                        if (scriptedStride >
                                                std::numeric_limits<std::uint64_t>::max()-scriptedNextIteration)
                                            scriptedIdsExhausted=true;
                                        else scriptedNextIteration+=scriptedStride;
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
                    workerControl.promotedBaselineRevision = nullptr;
                    if (!gpu && migrationSeconds == 0u &&
                        (!control || !control->promotedBaselineInputs || control->promotedBaselineRevision)) {
                        workerControl.promotedBaselineRevision = [&]() {
                            return promotedRevision.load() +
                                    (control && control->promotedBaselineRevision ? control->promotedBaselineRevision() : 0u);
                        };
                    }
                    if (collecting) {
                        workerControl.collectedBase =
                                [&, workerIndex, stop = workerControl.stopRequested,
                                 cancel = workerControl.cancellationRequested](
                                        std::uint64_t collection, std::optional<SearchLiveUpdate> best) {
                                    return collecting->Enter(workerIndex, collection, std::move(best), [&] {
                                        return (stop && stop()) || (cancel && cancel());
                                    });
                                };
                    }
                    if (scripted && !causal) workerControl.claimIterations = claimScripted;
                    if (gpu && !causal && !fixedFamilyShards &&
                        (!attemptWindowPool || !control || control->iterationIndexStride == 1u) &&
                        (!attemptWindowPool || !workerControl.claimIterations)) {
                        workerControl.claimIterations =
                                [&](std::uint32_t count) {
                                    return nextGpuIteration.fetch_add(
                                            count, std::memory_order_relaxed);
                                };
                    }
                    if (causal && workerControl.iterationLimit != 0u) {
                        // Only the coordinator budgets logical work. Preserve
                        // an explicit baseline-only request for local setup.
                        workerControl.iterationLimit.reset();
                    } else if (control != nullptr && control->iterationLimit) {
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
                    workerControl.iterationIndexOffset = causal ? upstreamOffset
                            : upstreamOffset + workerIndex * upstreamStride;
                    workerControl.iterationIndexStride = causal ? 1u : upstreamStride * workerCount;
                    if (fixedFamilyShards) {
                        const auto total = *control->iterationLimit;
                        workerControl.iterationIndexOffset = upstreamOffset + total / workerCount * workerIndex +
                                std::min<std::uint64_t>(workerIndex, total % workerCount);
                        workerControl.iterationIndexStride = 1u;
                    }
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
                        flatSettings["collectAttempts"] = std::to_string(collections.attempts);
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
                    if (collecting) collecting->Leave(workerIndex);
                    std::lock_guard<std::mutex> guard(stateMutex);
                    if (attemptWindowPool)
                        states[workerIndex].statistics = SearchStatisticsUpdate{result.iterations,result.elapsed};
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
                    // (the workers of an ordered pool wait for each other's base)
                    if (!causal) {
                        try {
                            std::rethrow_exception(failure);
                        } catch (const NoEligibleEvaluation &error) {
                            if (error.attemptWindow) {
                                emptyShard = *error.attemptWindow;
                            } else if (!attemptWindowPool) {
                                // (a remote device sends no counts)
                                std::lock_guard<std::mutex> guard(stateMutex);
                                const auto &last = states[workerIndex].statistics;
                                emptyShard = AttemptWindowCounts{last ? last->iterations : 0u, 0u, 0u};
                            }
                        } catch (...) {
                        }
                    }
                    bool dropped = false;
                    if (gpu && !causal && !attemptWindowPool && !gpuDevices[workerIndex].remote.empty()) {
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
                    if (!dropped && !emptyShard) {
                        internalCancellation.store(
                                true, std::memory_order_relaxed);
                    }
                    if (collecting) collecting->Leave(workerIndex);
                    std::lock_guard<std::mutex> guard(stateMutex);
                    if (emptyShard)
                        states[workerIndex].statistics = SearchStatisticsUpdate{emptyShard->iterations,
                            std::chrono::steady_clock::now()-started};
                    states[workerIndex].emptyShard = emptyShard;
                    if (!emptyShard) states[workerIndex].failure = failure;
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
    std::optional<SearchResult> lastOrderedCertificate;
    auto nextReduction =
            std::chrono::steady_clock::now() +
            std::chrono::milliseconds(100);
    try {
        while (completedWorkers < workerCount) {
            std::vector<std::optional<SearchStatisticsUpdate>>
                    statisticsUpdates;
            std::vector<std::optional<SearchLiveUpdate>> liveUpdates;
            std::uint64_t emptyIterations = 0u;
            std::uint64_t emptyEvaluatorCalls = 0u;
            std::uint64_t emptyMutations = 0u;
            std::optional<SearchLiveUpdate> scriptedCandidate;
            std::deque<OrderedPublication> publications;
            std::uint64_t observedScriptedImprovements = 0u;
            std::uint64_t observedAdmissions = 0u;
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
                    if (state.emptyShard) {
                        emptyIterations += state.emptyShard->iterations;
                        emptyEvaluatorCalls += state.emptyShard->evaluatorCalls;
                        emptyMutations += state.emptyShard->mutations;
                    }
                }
                if (causal) {
                    observedAdmissions = ordered->Admitted();
                    if (!orderedPublications.empty()) {
                        publications.swap(orderedPublications);
                        stateChanged.notify_all();
                    }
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
            if (causal) statisticsIterations = observedAdmissions;
            if ((haveStatistics || causal) && control != nullptr &&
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
            std::uint64_t iterations = emptyIterations;
            std::uint64_t evaluatorCalls = emptyEvaluatorCalls;
            std::uint64_t totalMutationCount = emptyMutations;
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
            if (causal) iterations = observedAdmissions;
            else if (attemptWindowPool) iterations = statisticsIterations;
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
            if (gpu && causal && control && control->liveChanged) {
                for (auto &entry : publications) {
                    lastOrderedCertificate = certifyOrdered(entry.row, entry.under);
                    entry.row.bestState = lastOrderedCertificate->bestState;
                    entry.row.mutationImprovementCount = entry.improvements;
                    entry.row.iterations = entry.row.winningIterationIndex
                            ? *entry.row.winningIterationIndex - control->iterationIndexOffset + 1u : 0u;
                    entry.row.elapsed = std::chrono::steady_clock::now() - started;
                    entry.row.lastImprovementElapsed = entry.improvements
                            ? std::optional(entry.row.elapsed) : std::nullopt;
                    if (entry.improvements && control->sampleImprovementTimelines) {
                        if (!timelineSampler) timelineSampler = std::make_unique<TimelineSamplingRuntime>(
                                CloneTimelineSamplingRuntime(sourceSandbox, request.simulationHorizonMs));
                        entry.row.bestTimeline = SampleTimeline(*timelineSampler, entry.row.bestInputs, control, false);
                    }
                    control->liveChanged(entry.row);
                }
            } else if (control != nullptr && control->liveChanged &&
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
                    try {
                        aggregate.bestTimeline = SampleTimeline(
                                *timelineSampler,
                                aggregate.bestInputs,
                                control,
                                false);
                    } catch (const SearchCancelled &) {
                        throw;
                    } catch (const std::exception &error) {
                        // (another machine's best, inputs this simulation refuses: it has no run to show, and the
                        // other devices' search goes on)
                        if (!gpu) throw;
                        diagnostics::Log("search: a device's best could not be simulated here: %s", error.what());
                        aggregate.bestTimeline.clear();
                        timelineSampler.reset();
                    }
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

    if (scripted && !causal) {
        // Stop can leave gaps in the IDs. Fold all completed attempts in
        // logical order before publishing the session.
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
    std::uint64_t deviceBatches = 0u;
    std::uint64_t totalMutationCount = 0u;
    for (std::size_t index = 0u; index < states.size(); ++index) {
        if (states[index].dropped) {
            continue;
        }
        if (const auto &empty = states[index].emptyShard) {
            iterations += empty->iterations;
            evaluatorCalls += empty->evaluatorCalls;
            totalMutationCount += empty->mutations;
            continue;
        }
        if (!states[index].result) {
            throw std::runtime_error(
                    "search worker completed without a search result");
        }
        const SearchResult &result = *states[index].result;
        iterations += result.iterations;
        evaluatorCalls += result.evaluatorCalls;
        deviceBatches += result.deviceBatches;
        totalMutationCount += result.totalMutationCount;
        if (!bestWorker ||
            preferShared(result, *states[*bestWorker].result)) {
            bestWorker = index;
        }
    }

    std::optional<SearchResult> found;
    if (bestWorker) found = std::move(states[*bestWorker].result);
    // A device that dropped out took its result with it, not the best it had shown: that one is simulated here, and
    // counts if it is the search's best (or its only one: the others may have found none).
    if (!scripted) {
        const SearchLiveUpdate *kept = nullptr;
        for (const CpuWorkerState &state : states) {
            if (state.dropped && state.live && state.live->winnerSource == SearchWinnerSource::Mutation &&
                (kept == nullptr || preferShared(*state.live, *kept)))
                kept = &*state.live;
        }
        if (kept != nullptr && (!found || betterShared(*kept, *found))) {
            SearchRunControl replayed;
            replayed.sampleBestTimeline = false;
            replayed.sampleImprovementTimelines = false;
            if (control != nullptr) {
                replayed.cancellationRequested = control->cancellationRequested;
                replayed.evaluationEndTimeLimitMs = control->evaluationEndTimeLimitMs;
            }
            try {
                SearchResult rebuilt = ReplayExactSearchInputs(request, kept->bestInputs, replayed);
                if (!found || betterShared(rebuilt, *found)) {
                    rebuilt.winnerSource = kept->winnerSource;
                    rebuilt.winningIterationIndex = kept->winningIterationIndex;
                    rebuilt.winningMutationCount = kept->winningMutationCount;
                    rebuilt.bestInputs = kept->bestInputs;
                    found = std::move(rebuilt);
                    diagnostics::Log("search: the best is one of a device that dropped out");
                }
            } catch (const SearchCancelled &) {
                throw;
            } catch (const std::exception &error) {
                diagnostics::Log("search: the best of a device that dropped out does not simulate here: %s", error.what());
            }
        }
    }
    if (!found) {
        throw NoEligibleEvaluation(AttemptWindowCounts{iterations, evaluatorCalls, totalMutationCount});
    }
    SearchResult result = std::move(*found);
    if (scripted) {
        if (!scriptedBest) {
            throw std::runtime_error(
                    "no attempt satisfied the custom target");
        }
        const std::int64_t evaluationTimeMs = causal
                ? static_cast<std::int64_t>(scriptedBest->bestState.timeMs)
                : static_cast<std::int64_t>(scriptedBest->bestEvaluationTimeMs);
        if (evaluationTimeMs < 0 ||
            evaluationTimeMs % kSearchTickDurationMs != 0 ||
            evaluationTimeMs > request.simulationHorizonMs) {
            throw std::runtime_error(
                    "custom target winner time is not a whole tick");
        }
        if (causal && gpu) {
            if (!lastOrderedCertificate ||
                lastOrderedCertificate->winningIterationIndex != scriptedBest->winningIterationIndex)
                lastOrderedCertificate = certifyOrdered(*scriptedBest, ordered->AcceptedUnder());
            result.bestState = lastOrderedCertificate->bestState;
            result.bestSnapshot = lastOrderedCertificate->bestSnapshot;
        } else {
            auto winnerSandbox = Require(ClonePhysicsSandbox(sourceSandbox), "cloning custom target winner sandbox");
            Require(winnerSandbox.ReplaceInputs(scriptedBest->bestInputs), "loading custom target winner inputs");
            result.bestState = Require(winnerSandbox.AdvanceTicks(
                            static_cast<std::uint32_t>(evaluationTimeMs / kSearchTickDurationMs)),
                    "reconstructing custom target winner");
            result.bestSnapshot = Require(winnerSandbox.CaptureState(), "capturing custom target winner");
        }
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
        if (control && control->recordWindowClock && !causal)
            result.windowClock = scriptedBest->windowClock;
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
    result.iterations = causal ? ordered->Admitted() : iterations;
    result.evaluatorCalls = evaluatorCalls;
    result.deviceBatches = deviceBatches;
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
    if (const auto *reason = HeldSearchFeature(request)) throw std::invalid_argument(reason);
    if (const auto *error = LastImprovementSearchRestriction(request))
        throw std::invalid_argument(error);
    if (const auto *error = StuntPointsSearchRestriction(request))
        throw std::invalid_argument(error);
    if (const auto *error = CarTriggerDistanceSearchRestriction(request))
        throw std::invalid_argument(error);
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

const char *LastImprovementSearchRestriction(const SearchRequest &request, bool deviceGroup) {
    if (!request.condition || !request.condition->UsesLastImprovementState()) return nullptr;
    if (deviceGroup || !request.remoteDevice.empty()) {
        // Wall-clock rules have no replayable scoring instant across machines.
        // Candidate-count and all simulation-time fields are deterministic.
        const auto hasWallClock = [](const auto &rules) {
            using Value = forevervalidator::experimental::PhysicsSandboxCudaConditionValue;
            using Opcode = forevervalidator::experimental::PhysicsSandboxCudaConditionOpcode;
            return std::any_of(rules.begin(), rules.end(), [](const auto &op) {
                return (op.opcode == Opcode::Scalar || op.opcode == Opcode::Vector) &&
                       (op.value == Value::CurrentTime || op.value == Value::LastImprovementTime ||
                        op.value == Value::LastRestartTime);
            });
        };
        if (hasWallClock(request.condition->cuda.instructions) ||
            std::any_of(request.condition->cuda.windows.begin(), request.condition->cuda.windows.end(),
                        [&](const auto &window) { return hasWallClock(window.instructions); }))
            return "Across devices, last-improvement car fields cannot be combined with wall-clock conditions.";
    }
    return nullptr;
}

bool AttemptWindowNeedsClock(const SearchRequest &request) {
    return request.condition && request.condition->WindowsUseAttemptContext() &&
           (request.condition->UsesSearchClock() || (request.evaluationTarget.id == kScriptedTargetEvaluationId &&
                ScriptedTargetUsesSearchClock(request.evaluationTarget.settings,kSearchTickDurationMs)));
}

bool RequestUsesStuntPoints(const SearchRequest &request) {
    return (request.condition && request.condition->UsesStuntPoints()) ||
           (request.evaluationTarget.id == kScriptedTargetEvaluationId &&
            ScriptedTargetUsesStuntPoints(request.evaluationTarget.settings, kSearchTickDurationMs));
}

bool RequestUsesBodyAngularVelocity(const SearchRequest &r) {
    if (r.condition) {
        const auto &program = r.condition->cuda;
        if (UsesBodyAngularVelocity(program.instructions) || std::any_of(program.windows.begin(), program.windows.end(),
                [](const auto &window) { return UsesBodyAngularVelocity(window.instructions); })) return true;
    }
    return r.evaluationTarget.id == kScriptedTargetEvaluationId &&
        ScriptedTargetUsesBodyAngularVelocity(r.evaluationTarget.settings, kSearchTickDurationMs);
}

bool RequestUsesPitchAndLapsOf052(const SearchRequest &r) {
    if (r.condition) {
        const auto &program = r.condition->cuda;
        if (UsesPitchAndLapsOf052(program.instructions) || std::any_of(program.windows.begin(), program.windows.end(),
                [](const auto &window) { return UsesPitchAndLapsOf052(window.instructions); })) return true;
    }
    return r.evaluationTarget.id == kScriptedTargetEvaluationId &&
        ScriptedTargetUsesPitchAndLapsOf052(r.evaluationTarget.settings, kSearchTickDurationMs);
}

std::uint32_t RequestTemporalPredicateCount(const SearchRequest &request) {
    auto count = request.condition ? request.condition->TemporalPredicateCount() : 0u;
    if (request.evaluationTarget.id == kScriptedTargetEvaluationId)
        count += ScriptedTargetTemporalPredicateCount(request.evaluationTarget.settings, kSearchTickDurationMs);
    return count;
}

bool RequestUsesTurnedBox(const SearchRequest &r) {
    const auto &settings = r.evaluationTarget.settings;
    if (r.evaluationTarget.id == kVolumeEntryEvaluationId) {
        const auto angles = ReadBoxAngles(settings);
        return angles && angles->turned();
    }
    const auto triggers = settings.find("triggers");
    if (r.evaluationTarget.id != kScriptedTargetEvaluationId || triggers == settings.end()) return false;
    const auto all = DecodeConditionTriggers(triggers->second);
    return std::any_of(all.begin(), all.end(), [](const ConditionTrigger &t) {
        return t.kind == ConditionTrigger::Kind::Box && (t.yawDegrees != 0.0 || t.pitchDegrees != 0.0 || t.rollDegrees != 0.0);
    });
}

bool RequestUsesExtendedSearchFamily(const SearchRequest &r) {
    if (RequestUsesBodyAngularVelocity(r) || RequestUsesTurnedBox(r) || RequestUsesPitchAndLapsOf052(r)) return true;
    if ((r.condition && (r.condition->UsesLastImprovementState() || r.condition->UsesCarTriggerDistance() ||
                         r.condition->cuda.windowsMetBefore != 0 || r.condition->WindowsUseAttemptContext())) ||
        (RequestUsesStuntPoints(r) || RequestTemporalPredicateCount(r) != 0u)) return true;
    return r.evaluationTarget.id == kScriptedTargetEvaluationId &&
        (ScriptedTargetUsesCarTriggerDistance(r.evaluationTarget.settings, kSearchTickDurationMs) ||
         ScriptedTargetUsesTriggerZones(r.evaluationTarget.settings, kSearchTickDurationMs, true));
}

const char *StuntPointsSearchRestriction(const SearchRequest &request, bool) {
    if (!RequestUsesStuntPoints(request)) return nullptr;
    if (IsGpuBackend(request.backend) &&
        request.backend != PhysicsBackend::Cuda && request.backend != PhysicsBackend::Hip) {
        return "Stunt points (race.stunts / car.points) need a CPU, CUDA, or HIP device.";
    }
    return nullptr;
}

const char *HeldSearchFeature(const SearchRequest &request) {
    const auto temporals = RequestTemporalPredicateCount(request);
    if (temporals != 0u) {
        if (!release_search::kTemporalTickPredicates) return release_search::kTemporalTickNotice;
        if (temporals > forevervalidator::experimental::kMaximumTemporalPredicates)
            return "A search allows at most eight readings of the latest ticks (ticks_at_least, ticks_ago, sum_ticks, max_ticks, first) in its Conditions and Custom target together, those inside another one included.";
        if (IsGpuBackend(request.backend) &&
            request.backend != PhysicsBackend::Cuda && request.backend != PhysicsBackend::Hip)
            return "Readings of the latest ticks (ticks_at_least, ticks_ago, sum_ticks, max_ticks, first) need a CPU, CUDA, or HIP device.";
    }
    if (IsGpuBackend(request.backend) && request.backend != PhysicsBackend::Cuda && request.backend != PhysicsBackend::Hip &&
        request.evaluationTarget.id == kScriptedTargetEvaluationId &&
        ScriptedTargetUsesTriggerZones(request.evaluationTarget.settings, kSearchTickDurationMs, false))
        return "Entering a box or shape, and the distance to a shape, need a CPU, CUDA, or HIP device in a Custom target.";
    if (request.evaluationTarget.id == kScriptedTargetEvaluationId) {
        const auto script = request.evaluationTarget.settings.find("script");
        if (script != request.evaluationTarget.settings.end())
            if (const auto *notice = release_search::HeldScriptFeature(script->second)) return notice;
    }
    if (!release_search::kLastImprovementCar && request.condition && request.condition->UsesLastImprovementState())
        return release_search::kLastCarNotice;
    if (!release_search::kStuntExpressions && RequestUsesStuntPoints(request))
        return release_search::kStuntNotice;
    if (!release_search::kCarTriggerDistance &&
        ((request.condition && request.condition->UsesCarTriggerDistance()) ||
         (request.evaluationTarget.id == kScriptedTargetEvaluationId &&
          ScriptedTargetUsesCarTriggerDistance(request.evaluationTarget.settings, kSearchTickDurationMs))))
        return release_search::kCarTriggerNotice;
    return nullptr;
}

const char *CarTriggerDistanceSearchRestriction(const SearchRequest &, bool) {
    // Each admitted worker binds the same request to its own decoded copy
    // of the map; the room negotiates support before dispatch.
    return nullptr;
}

SearchResult RunSearchOnDevices(const SearchRequest &request,
                                const std::vector<SearchDevice> &devices,
                                const DeviceSearchRunner &runOnDevice,
                                const SearchRunControl *control) {
    if (const auto *reason = HeldSearchFeature(request)) throw std::invalid_argument(reason);
    if (devices.empty()) throw std::invalid_argument("no GPU to search on");
    if (const auto *error = LastImprovementSearchRestriction(request, true))
        throw std::invalid_argument(error);
    if (const auto *error = StuntPointsSearchRestriction(request, true))
        throw std::invalid_argument(error);
    if (const auto *error = CarTriggerDistanceSearchRestriction(request, true))
        throw std::invalid_argument(error);
    PreparedSearch prepared = PrepareSearch(request, control);
    return RunWorkerPool(prepared.executionRequest, *prepared.searchRegistration,
                         *prepared.evaluationRegistration, control, devices, &runOnDevice);
}

static SearchResult RunSearchWithNativeInputs(const SearchRequest &request,
                                              const SearchRunControl *control,
                                              const std::vector<SandboxInputEvent> *exactInputs) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;

    PreparedSearch prepared = PrepareSearch(request, control);
    const SearchAlgorithmRegistration *const searchRegistration = prepared.searchRegistration;
    const EvaluationTargetRegistration *const evaluationRegistration =
            prepared.evaluationRegistration;
    const SearchRequest &executionRequest = prepared.executionRequest;

    if (request.backend == PhysicsBackend::MultiThreadedCpu) {
        return RunWorkerPool(
                executionRequest,
                *searchRegistration,
                *evaluationRegistration,
                control);
    }

    CheckCancellation(control);
    const ReplayIdentity identity{request.replayPath};
    PhysicsSandboxOptions options = CanonicalOptions(request, ToForeverValidatorBackend(request.backend));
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
                cached->sandbox->ReplaceInputs(exactInputs ? *exactInputs :
                                                BuildBaselineOrThrow(request, cached->initialInputs)),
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
            sandbox.ReplaceInputs(exactInputs ? *exactInputs : BuildBaselineOrThrow(request, canonicalInputs)),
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

SearchResult RunSearch(const SearchRequest &request, const SearchRunControl *control) {
    return RunSearchWithNativeInputs(request, control, nullptr);
}

SearchResult ReplayExactSearchInputs(const SearchRequest &request,
                                    const std::vector<SandboxInputEvent> &inputs,
                                    SearchRunControl control) {
    auto replay = request;
    replay.backend = kAuxiliarySimulationBackend;
    replay.parallelSampleCount = 1u;
    replay.calibrateCudaParallelSampleCount = false;
    replay.remoteDevice.clear();
    control.iterationLimit = 0u;
    return RunSearchWithNativeInputs(replay, &control, &inputs);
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

std::optional<std::uint64_t> ReadMapFingerprint(const SearchRequest &request) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    const ReplayIdentity identity{request.replayPath};
    const auto replay = ReadReplayFileUtf8(request.replayPath, identity);
    if (!replay) return std::nullopt;
    std::optional<PhysicsSandbox> sandbox =
            CopyLoadedMap(request.packDirectory, request.replayPath, request.validationSeed, replay.Value());
    if (!sandbox) {
        auto source = OpenSearchPacks(request.packDirectory);
        if (!source) return std::nullopt;
        auto created = CreatePhysicsSandbox(std::move(source).Value(),
                                            CanonicalOptions(request, SimulationBackend::OptimizedCpu));
        if (!created) return std::nullopt;
        sandbox.emplace(std::move(created).Value());
        if (!sandbox->LoadScenario({replay.Value().data(), replay.Value().size()}, identity)) return std::nullopt;
    }
    const auto scene = sandbox->ReadScene();
    if (!scene) return std::nullopt;
    return scene.Value().raceRules.mapFingerprint;
}

AttemptsPreview PreviewAttempts(const SearchRequest &request, std::size_t count, const SearchRunControl *control) {
    if (const auto *reason = HeldSearchFeature(request)) throw std::invalid_argument(reason);
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    const EvaluationTargetRegistration *const target = FindEvaluationTarget(request.evaluationTarget.id);
    if (target == nullptr) throw std::invalid_argument("unknown target: " + request.evaluationTarget.id);
    const ReplayIdentity identity{request.replayPath};
    const PhysicsSandboxOptions options = CanonicalOptions(request, SimulationBackend::OptimizedCpu);
    // a map the app has loaded already (a race view's), else loaded here
    const AssetBytes replay = Require(ReadReplayFileUtf8(request.replayPath, identity), "reading replay");
    std::optional<PhysicsSandbox> sandbox =
            CopyLoadedMap(request.packDirectory, request.replayPath, request.validationSeed, replay);
    if (!sandbox || !sandbox->SetSimulationHorizonMs(request.simulationHorizonMs)) {
        AssetSource source = Require(OpenSearchPacks(request.packDirectory), "opening pack directory");
        sandbox.emplace(Require(CreatePhysicsSandbox(std::move(source), options), "creating sandbox"));
        Require(sandbox->LoadScenario({replay.data(), replay.size()}, identity), "loading scenario");
    }
    sandbox->SetRecordContactChecks(options.recordContactChecks);
    CheckCancellation(control);
    CheckMapFingerprint(request, *sandbox);
    CheckStuntsMap(request, *sandbox);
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
    std::optional<ConditionProgram> boundCondition;
    const ConditionProgram *const condition = PrepareConditionGeometry(request, *sandbox, boundCondition);
    const bool referenceState = condition && condition->UsesLastImprovementState();
    const ConditionExecutionContext at{};
    std::optional<PhysicsSandboxStateView> baseScoringState;
    // the conditions' windowed rules: runs followed to the last window's end
    const bool windowed = condition != nullptr && condition->HasWindows();
    const bool conditionTimeline = windowed || (condition && condition->HasTemporalPredicates());
    const std::int64_t runEnd = windowed ? std::max<std::int64_t>(plan.endTimeMs, condition->WindowsEndMs())
                                         : plan.endTimeMs;
    // a run from the state given to its end, scored from the plan's start
    const auto run = [&](PreviewedRun &into, PhysicsSandboxStateView state,
                         ConditionWindowState windows, bool base) {
        ConditionExecutionContext candidateContext;
        if (referenceState) {
            candidateContext.seedLastImprovement = base;
            candidateContext.lastImprovementState = !base && baseScoringState ? &*baseScoringState : nullptr;
        }
        std::optional<PhysicsSandboxStateView> last(std::move(state)), now(std::in_place);
        std::unique_ptr<IterationEvaluationSession> session = evaluator->CreateSession();
        const std::int64_t observeFrom = plan.startTimeMs - static_cast<std::int64_t>(kSearchTickDurationMs);
        for (; static_cast<std::int64_t>(last->timeMs) < runEnd &&
               last->timeMs < request.simulationHorizonMs && !windows.failed && !last->raceGivenUp;
             std::swap(last, now)) {
            if (last->timeMs / kSearchTickDurationMs % 32u == 0u) CheckCancellation(control);
            Require(sandbox->AdvanceTicks(1u, *now), "advancing a previewed run");
            into.positions.push_back({now->car.position.x, now->car.position.y, now->car.position.z});
            if (now->raceGivenUp) break;
            const bool counts = !conditionTimeline || condition->Tick(*last, *now, candidateContext, windows);
            if (static_cast<std::int64_t>(last->timeMs) < observeFrom || session->IsComplete() ||
                static_cast<std::int64_t>(now->timeMs) > plan.endTimeMs) continue;
            session->SetExecutionContext(candidateContext);
            const bool eligible = condition == nullptr ||
                    (conditionTimeline ? counts : condition->Evaluate(*last, *now, candidateContext));
            if (!eligible) session->ObserveRejectedTick(*last, *now);
            const std::optional<EvaluationSample> sample = eligible ? session->Observe(last, *now) : std::nullopt;
            if (sample && (!into.sample || evaluator->CompareAtEndOnly() || evaluator->IsBetter(*sample, *into.sample))) {
                if (base && referenceState && (!evaluator->CompareAtEndOnly() ||
                                              sample->timeMs == static_cast<double>(now->timeMs)))
                    baseScoringState = *now;
                into.sample = sample;
            }
            if (now->raceCompleted) break;
        }
        if (windowed && !condition->Met(windows)) into.sample.reset();
        if (base && !into.sample) baseScoringState.reset();
    };
    AttemptsPreview preview;
    // the base run, and the state the attempts branch from (the tick before
    // the earliest change)
    Require(sandbox->ReplaceInputs(baseline), "applying the base inputs");
    const auto first = request.evaluationTarget.id == kScriptedTargetEvaluationId &&
                       ScriptedTargetTemporalPredicateCount(request.evaluationTarget.settings, kSearchTickDurationMs) != 0u
            ? std::min<std::int64_t>(earliest, plan.startTimeMs) : earliest;
    // A temporal Custom session must observe its pre-mutation scoring
    // prefix too. Replaying a bounded preview from here preserves it for
    // both the base and each attempt without changing the editable inputs.
    const std::int64_t branchMs = std::max<std::int64_t>(0, first - static_cast<std::int64_t>(kSearchTickDurationMs));
    PhysicsSandboxStateView state = Require(sandbox->ReadState(), "reading the start");
    std::vector<std::array<float, 3>> before;
    ConditionWindowState prefixWindows;   // (the base up to the branch, the same for every attempt)
    while (static_cast<std::int64_t>(state.timeMs) < branchMs) {
        CheckCancellation(control);
        std::optional<PhysicsSandboxStateView> last;
        if (conditionTimeline) last = state;
        Require(sandbox->AdvanceTicks(1u, state), "advancing the base run");
        if (state.raceGivenUp) break;
        if (conditionTimeline) condition->Tick(*last, state, at, prefixWindows);
        before.push_back({state.car.position.x, state.car.position.y, state.car.position.z});
    }
    const PhysicsSandboxState branch = Require(sandbox->CaptureState(), "capturing the branch");
    preview.base.positions = before;
    run(preview.base, state, prefixWindows, true);
    for (std::size_t index = 0u; index < count; ++index) {
        const MutationResult mutated = mutator.Mutate({baseline, index, 0u, kSearchTickDurationMs});
        Require(sandbox->RestoreState(branch), "restoring the branch");
        Require(sandbox->ReplaceInputs(mutated.inputs), "applying an attempt's inputs");
        PreviewedRun attempt;
        attempt.positions = before;
        run(attempt, Require(sandbox->ReadState(), "reading the branch"), prefixWindows, false);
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
