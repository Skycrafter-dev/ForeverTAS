#ifndef FOREVERTAS_SEARCHES_SEARCH_ALGORITHM_H
#define FOREVERTAS_SEARCHES_SEARCH_ALGORITHM_H

#include "evaluators/iteration_evaluator.h"
#include "conditions/condition_program.h"
#include "mutations/input_mutator.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <optional>
#include <string>
#include <stdexcept>
#include <vector>

#include <forevervalidator/experimental/physics_sandbox.h>

namespace forevertas {
struct WindowClockEvidence;

enum class SearchWinnerSource : std::uint8_t {
    Baseline,
    Mutation,
};

enum class SearchIterationPhase : std::uint8_t {
    Pending,
    Started,
    Cancelled,
};

enum class SearchProgressStage : std::uint8_t {
    OpeningPacksDirectory,
    ReadingScenario,
    CreatingSimulation,
    LoadingScenario,
    RestoringSimulation,
    ApplyingBaselineInputs,
    PreparingSearch,
    Baseline,
    Calibration,
    Mutations,
    FinalSamplingSetup,
    FinalSampling,
    // (a computer of an older version may report it: approximate physics' last best simulated again)
    ExactRebuild,
    // A group's search: no computer of the group searches for it yet.
    WaitingForGroupMachines,
    // A group's search: its computers search (completedWork: how many).
    SearchingOnGroup,
    // Other programs left no room for one attempt in the graphics card's
    // memory: the search goes on once there is some (or ends when stopped).
    WaitingForGpuMemory,
};

struct SearchProgress {
    SearchProgressStage stage = SearchProgressStage::OpeningPacksDirectory;
    std::uint64_t completedWork = 0u;
    std::uint64_t totalWork = 0u;
};

struct SearchTimelineFrame {
    std::int64_t timeMs = 0;
    float positionX = 0.0f;
    float positionY = 0.0f;
    float positionZ = 0.0f;
    float rotationX = 0.0f;
    float rotationY = 0.0f;
    float rotationZ = 0.0f;
    float rotationW = 1.0f;
    float accelerate = 0.0f;
    float brake = 0.0f;
    float steering = 0.0f;
    std::uint32_t checkpointsCollected = 0u;
    std::uint32_t checkpointsTotal = 0u;
    std::uint32_t completedLaps = 0u;
    std::uint32_t totalLaps = 1u;
    bool raceCompleted = false;
    std::optional<std::uint32_t> finishTimeMs;
    float linearSpeedX = 0.0f;
    float linearSpeedY = 0.0f;
    float linearSpeedZ = 0.0f;
    float signedSpeed = 0.0f;
    float turbo = 0.0f;
    float cameraFlightTransition = 0.0f;
    bool burning = false;
    bool gearChanged = false;
    std::array<bool, 4> wheelContact{{true, true, true, true}};
    std::array<bool, 4> wheelHasSurface{{true, true, true, true}};
    float cameraSupportUpX = 0.0f;
    float cameraSupportUpY = 1.0f;
    float cameraSupportUpZ = 0.0f;
    std::optional<std::uint32_t> stuntsScore = std::nullopt;
};

struct SearchLiveUpdate {
    SearchWinnerSource winnerSource = SearchWinnerSource::Baseline;
    std::optional<std::uint64_t> winningIterationIndex;
    std::size_t winningMutationCount = 0u;
    double bestScore = 0.0;
    double bestEvaluationTimeMs = 0.0;
    std::string bestEvaluationDescription;
    forevervalidator::experimental::PhysicsSandboxStateView bestState;
    std::vector<SandboxInputEvent> bestInputs;
    std::uint64_t iterations = 0u;
    std::uint64_t evaluatorCalls = 0u;
    std::uint64_t mutationImprovementCount = 0u;
    std::uint64_t totalMutationCount = 0u;
    std::chrono::steady_clock::duration elapsed{};
    std::optional<std::chrono::steady_clock::duration>
            lastImprovementElapsed;
    std::vector<SearchTimelineFrame> bestTimeline;
    std::vector<double> objectiveScores;
    std::vector<double> metricValues;
    // Produced at the actual scoring tick, before any remote transfer. Only
    // populated when submitting an ordered last-improvement attempt.
    std::shared_ptr<const std::vector<NativeConditionReading>> orderedReadings = nullptr;
    // The per-candidate evidence must follow the actual lane winner if the
    // multithreaded scripted judge chooses a different provisional result.
    std::shared_ptr<const WindowClockEvidence> windowClock = nullptr;
};

struct SearchStatisticsUpdate {
    std::uint64_t iterations = 0u;
    std::chrono::steady_clock::duration elapsed{};
};

// An exact CPU worker may evaluate a leased suffix in parallel, but it
// cannot publish a reference. The coordinator admits the IDs in order.
struct OrderedCpuAttempt {
    std::uint64_t id = 0u;
    std::uint64_t epoch = 0u;
    std::shared_ptr<const SearchLiveUpdate> accepted;
    double acceptedAtSeconds = 0.0;
    // What the attempt changes when the search builds on its best: the
    // accepted run, or an earlier one while improvements are collected
    // (searches/attempt_collections.h), accepted in baseEpoch.
    std::shared_ptr<const std::vector<SandboxInputEvent>> collectedBase = nullptr;
    std::uint64_t baseEpoch = 0u;

    const std::vector<SandboxInputEvent> &BaseInputs() const {
        return collectedBase ? *collectedBase : accepted->bestInputs;
    }
    std::uint64_t BaseEpoch() const noexcept { return collectedBase ? baseEpoch : epoch; }
};

struct SearchRunControl {
    std::function<bool()> stopRequested;
    std::function<bool()> cancellationRequested;
    std::function<void(const SearchProgress &)> progressChanged;
    std::function<bool()> beginIteration;
    std::function<void(const SearchStatisticsUpdate &)> statisticsChanged;
    // A search on several devices: each one's attempts so far, in its
    // devices' order.
    std::function<void(const std::vector<std::uint64_t> &)> deviceIterationsChanged;
    std::function<void(const SearchLiveUpdate &)> liveChanged;
    // Every CPU attempt is reported, including incomparable Pareto samples.
    std::function<void(std::optional<std::uint64_t>,
                       std::optional<SearchLiveUpdate>)> attemptCompleted;
    // Set by a pool that only keeps the best of those attempts: whether one
    // with this sample and this many inputs could still be it. One that could
    // not is reported without its sample (it could not later either).
    std::function<bool(const EvaluationSample &, std::size_t)> mayBecomeBest;
    // The coordinator owns the candidate ordinals and accepted reference.
    // The worker must submit an attempt (or no score) before asking again.
    std::function<std::optional<OrderedCpuAttempt>()> leaseOrderedCpuAttempt;
    // Replay concrete winner inputs under the *original* lease, not under
    // the newer reference that the winning attempt itself established.
    std::optional<OrderedCpuAttempt> verifyOrderedAttempt;
    std::function<void(const SearchLiveUpdate &)>
            improvementTimelineSampled;
    std::function<void(std::uint32_t)> cudaBatchSizeChanged;
    std::function<void()> cudaWinnerResolved;
    std::function<std::optional<std::vector<SandboxInputEvent>>()>
            promotedBaselineInputs;
    // Another number whenever promotedBaselineInputs may give other inputs
    // than before: asked for before each attempt, without a lock.
    std::function<std::uint64_t()> promotedBaselineRevision;
    // Threads that change their base together (CollectingThreads::Enter in
    // searches/attempt_collections.h): asked before a thread's first attempt
    // of a collection, with its own best, and once more at its end.
    std::function<std::optional<std::vector<SandboxInputEvent>>(
            std::uint64_t collection, std::optional<SearchLiveUpdate> best)>
            collectedBase;
    // Several GPUs on one search: the first of the next that many candidates
    // (a GPU claims a block of its batches at a time), so no two GPUs try the
    // same candidate.
    std::function<std::uint64_t(std::uint32_t)> claimIterations;
    // Several devices on one search: whether the first best is the better, as
    // the search ranks them (a device made of several machines, a group's,
    // keeps the best of theirs).
    std::function<bool(const SearchLiveUpdate &, const SearchLiveUpdate &)>
            preferLive;
    // Several devices on one search: the search's best so far (a group's
    // machines learn it, whichever device found it).
    std::function<std::optional<SearchLiveUpdate>()> searchBest;
    // Several searches at once on this computer (one a tab, docs/TABS.md):
    // the turns each takes on what it shares with the others. cpuTurn:
    // before each attempt on a CPU thread (worker: the thread's index among
    // the search's, cpuWorkerIndex), true when it may run, false when it did
    // not get its turn within wait (the caller checks stop and cancellation,
    // then asks again). deviceTurn: before each batch on a device (a GPU), the same way;
    // deviceTurnDone after the batch, run or not.
    std::function<bool(std::uint32_t worker, std::chrono::milliseconds wait)> cpuTurn;
    std::function<bool(forevervalidator::SimulationBackend device, std::chrono::milliseconds wait)>
            deviceTurn;
    std::function<void(forevervalidator::SimulationBackend device)> deviceTurnDone;
    std::uint32_t cpuWorkerIndex = 0u;
    std::optional<std::uint64_t> iterationLimit;
    std::optional<std::int64_t> evaluationEndTimeLimitMs;
    std::uint64_t iterationIndexOffset = 0u;
    std::uint64_t iterationIndexStride = 1u;
    bool sampleImprovementTimelines = true;
    bool sampleBestTimeline = true;
    bool reuseLoadedSandbox = false;
    // Exact replay of a remotely qualified candidate: replay the same inputs
    // without mutating again, under its known search ordinal (baseline is 0).
    std::optional<std::uint64_t> verifyWindowOrdinal = std::nullopt;
    bool recordWindowClock = false;
    std::shared_ptr<const WindowClockEvidence> verifyWindowClock = nullptr;
};

class SearchCancelled final : public std::exception {
public:
    const char *what() const noexcept override {
        return "search cancelled";
    }
};

// A GPU search's winner that the CPU does not confirm ends the search with a
// "parity error": its message says what each one got, and after this line
// the inputs the GPU found (they are kept: the CPU's run of them is real).
inline constexpr char kParityErrorInputsLine[] = "Inputs the GPU found:";

// What a search (or a pool's worker) without a result had run.
struct AttemptWindowCounts {
    std::uint64_t iterations, evaluatorCalls, mutations;
};

class NoEligibleEvaluation final : public std::runtime_error {
public:
    explicit NoEligibleEvaluation(std::optional<AttemptWindowCounts> counts = std::nullopt)
        : std::runtime_error("no iteration satisfied the selected evaluation target"), attemptWindow(counts) {}
    const std::optional<AttemptWindowCounts> attemptWindow;
};

struct SearchExecutionContext {
    struct ResolvedCudaWinner {
        forevervalidator::experimental::PhysicsSandboxStateView view;
        forevervalidator::experimental::PhysicsSandboxState snapshot;
        std::optional<EvaluationSample> evaluation;
    };

    forevervalidator::experimental::PhysicsSandbox &sandbox;
    std::uint32_t tickDurationMs;
    const InputMutator &mutator;
    const IterationEvaluator &evaluator;
    const SearchRunControl *control = nullptr;
    std::uint32_t cudaBatchSize = 1u;
    bool calibrateCudaBatchSize = false;
    const std::vector<forevervalidator::experimental::
                              PhysicsSandboxCudaModifier>
            *cudaModifiers = nullptr;
    const forevervalidator::experimental::PhysicsSandboxCudaEvaluator
            *cudaEvaluator = nullptr;
    std::function<ResolvedCudaWinner(
            const std::vector<forevervalidator::experimental::
                                      PhysicsSandboxInputEvent> &,
            std::int64_t,
            std::uint32_t,
            const ConditionExecutionContext &)>
            resolveCudaWinner = {};
    std::uint32_t simulationHorizonMs = 6000u;
    const ConditionProgram *condition = nullptr;
    double searchStartedTimeSeconds = 0.0;
    // The device and setup a calibrated batch size holds for (empty: none
    // is remembered): a search started again on them starts at the size
    // calibration chose last time.
    std::string calibrationKey = {};
};

// The backend the search's candidates run on.
inline forevervalidator::SimulationBackend CandidateBackend(
        const SearchExecutionContext &context) noexcept {
    return context.sandbox.Backend();
}

struct SearchResult {
    SearchWinnerSource winnerSource = SearchWinnerSource::Baseline;
    std::optional<std::uint64_t> winningIterationIndex;
    std::size_t winningMutationCount = 0u;
    double bestScore = 0.0;
    double bestEvaluationTimeMs = 0.0;
    std::string bestEvaluationDescription;
    forevervalidator::experimental::PhysicsSandboxStateView bestState;
    std::vector<SandboxInputEvent> bestInputs;
    std::vector<SearchTimelineFrame> bestTimeline;
    std::uint64_t iterations = 0u;
    std::uint64_t evaluatorCalls = 0u;
    std::uint64_t mutationImprovementCount = 0u;
    std::uint64_t totalMutationCount = 0u;
    std::chrono::steady_clock::duration elapsed{};
    std::optional<std::chrono::steady_clock::duration>
            lastImprovementElapsed;
    forevervalidator::experimental::PhysicsSandboxState bestSnapshot;
    std::vector<double> objectiveScores;
    std::vector<double> metricValues;
    std::shared_ptr<const WindowClockEvidence> windowClock = nullptr;
    // The batches of attempts a GPU really simulated here (0: a CPU did all
    // of them, whatever device the search asked for).
    std::uint64_t deviceBatches = 0u;
};

class SearchAlgorithm {
public:
    virtual ~SearchAlgorithm() = default;
    virtual SearchResult Run(const SearchExecutionContext &context) const = 0;
};

}  // namespace forevertas

#endif
