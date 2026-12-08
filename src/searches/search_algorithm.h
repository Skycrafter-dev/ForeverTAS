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
    // Approximate physics: the last best rebuilt on exact physics.
    ExactRebuild,
    // A group's search: no computer of the group searches for it yet.
    WaitingForGroupMachines,
    // A group's search: its computers search (completedWork: how many).
    SearchingOnGroup,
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

// Approximate physics: what the twin (the faster copy of the physics the
// candidates ran on) scored for the best, before the bridge rebuilt it on exact
// physics, and how far the exact run strayed from the twin's path.
struct ApproximateResult {
    double score = 0.0;
    std::string description;
    // Unset for the baseline: its inputs are not rebuilt.
    std::optional<double> driftMeters;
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
    std::optional<ApproximateResult> approximate;
};

struct SearchStatisticsUpdate {
    std::uint64_t iterations = 0u;
    std::chrono::steady_clock::duration elapsed{};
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
    std::function<void(const SearchLiveUpdate &)>
            improvementTimelineSampled;
    std::function<void(std::uint32_t)> cudaBatchSizeChanged;
    std::function<void()> cudaWinnerResolved;
    std::function<std::optional<std::vector<SandboxInputEvent>>()>
            promotedBaselineInputs;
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
    // then asks again). deviceTurn: before each batch on a device (a GPU, or
    // the CPU threads Approximate physics runs a batch on), the same way;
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

class NoEligibleEvaluation final : public std::runtime_error {
public:
    NoEligibleEvaluation() : std::runtime_error("no iteration satisfied the selected evaluation target") {}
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
    // Approximate physics: the sandbox is optimized CPU, the candidates run on
    // the twin and each new best is rebuilt on exact physics. The twin runs on
    // its GPU engine (CUDA, or HIP in builds without CUDA), or, with
    // approximateCpuThreads, on that many CPU threads (the rebuild on one
    // more: the multi-threaded CPU backend's last worker).
    bool approximatePhysics = false;
    std::uint32_t approximateCpuThreads = 0u;
    // The device and setup a calibrated batch size holds for (empty: none
    // is remembered): a search started again on them starts at the size
    // calibration chose last time.
    std::string calibrationKey = {};
    // Approximate: how far (percent) its score of the base run may be from
    // exact physics' before the search stops; 0 = it never stops.
    std::uint32_t approximateTolerancePercent = 1u;
};

// The backend the search's candidates run on.
inline forevervalidator::SimulationBackend CandidateBackend(
        const SearchExecutionContext &context) noexcept {
#if FOREVERVALIDATOR_HAS_CUDA
    constexpr auto twinBackend = forevervalidator::SimulationBackend::Cuda;
#else
    constexpr auto twinBackend = forevervalidator::SimulationBackend::Hip;
#endif
    if (!context.approximatePhysics) return context.sandbox.Backend();
    return context.approximateCpuThreads != 0u
            ? forevervalidator::SimulationBackend::OptimizedCpu
            : twinBackend;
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
    std::optional<ApproximateResult> approximate;
};

class SearchAlgorithm {
public:
    virtual ~SearchAlgorithm() = default;
    virtual SearchResult Run(const SearchExecutionContext &context) const = 0;
};

}  // namespace forevertas

#endif
