#include "mutations/composite_input_mutator.h"
#include "mutations/input_event_formatter.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "replay_file_io.h"
#include "searches/basic_brute_force_search.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"
#include "searches/result_input_script.h"
#include "searches/tree_search.h"

#include <forevervalidator/native.h>
#if FOREVERVALIDATOR_HAS_CUDA
#endif

#include <algorithm>
#include <memory>
#include <optional>
#include <vector>
#include <utility>
#include <chrono>
#include <cmath>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace {

using forevervalidator::experimental::PhysicsSandbox;
using forevervalidator::experimental::PhysicsSandboxInputEvent;
using forevervalidator::experimental::PhysicsSandboxInputValueKind;
using forevervalidator::experimental::PhysicsSandboxStateView;

class IncrementingSteerMutator final : public forevertas::InputMutator {
public:
    forevertas::MutationResult Mutate(
            const forevertas::MutationRequest &request) const override {
        const forevertas::AnalogInputState baseline =
                forevertas::SteeringStateAt(
                        request.baselineInputs, 10);
        observedBaselines.push_back(baseline);
        std::vector<forevertas::SandboxInputEvent> inputs =
                request.baselineInputs;
        PhysicsSandboxInputEvent event;
        event.timeMs = 10;
        event.action = forevertas::SandboxInputAction::Steer;
        event.value.kind = PhysicsSandboxInputValueKind::Analog;
        event.value.analog = forevertas::SaturateAnalogInputState(
                static_cast<std::int64_t>(baseline) + 4096);
        inputs.push_back(event);
        forevertas::NormalizeMutableInputEvents(
                inputs,
                request.baselineInputs,
                request.tickDurationMs,
                request.mutableFromTimeMs);
        return {
                inputs,
                forevertas::EffectiveInputChangeCount(
                        request.baselineInputs, inputs)};
    }

    std::int64_t EarliestMutationTimeMs() const override {
        return 10;
    }

    forevertas::MutationTimeRange AffectedTimeRange() const override {
        return {10, 10};
    }

    mutable std::vector<forevertas::AnalogInputState>
            observedBaselines;
};

class OversizedWindowMutator final : public forevertas::InputMutator {
public:
    forevertas::MutationResult Mutate(
            const forevertas::MutationRequest &) const override {
        forevertas::MutationWindowPatch patch;
        patch.minimumTimeMs = 10;
        patch.maximumTimeMs = 100000;
        PhysicsSandboxInputEvent inReplay;
        inReplay.timeMs = 10;
        inReplay.action = forevertas::SandboxInputAction::Steer;
        inReplay.value.kind = PhysicsSandboxInputValueKind::Analog;
        inReplay.value.analog = 4096;
        PhysicsSandboxInputEvent beyondReplay = inReplay;
        beyondReplay.timeMs = 100000;
        beyondReplay.value.analog = 8192;
        patch.events = {inReplay, beyondReplay};
        return {{}, 2u, std::move(patch)};
    }

    std::int64_t EarliestMutationTimeMs() const override {
        return 10;
    }

    forevertas::MutationTimeRange AffectedTimeRange() const override {
        return {10, 100000};
    }
};

class DeleteLastInputMutator final : public forevertas::InputMutator {
public:
    forevertas::MutationResult Mutate(
            const forevertas::MutationRequest &request) const override {
        std::vector<forevertas::SandboxInputEvent> inputs =
                request.baselineInputs;
        if (inputs.empty()) {
            return {std::move(inputs), 0u};
        }
        inputs.pop_back();
        return {std::move(inputs), 1u};
    }

    std::int64_t EarliestMutationTimeMs() const override {
        return 10;
    }

    forevertas::MutationTimeRange AffectedTimeRange() const override {
        return {10, 20};
    }
};

class SteeringSession final
    : public forevertas::IterationEvaluationSession {
public:
    std::unique_ptr<forevertas::IterationEvaluationSession> Clone()
            const override {
        return std::make_unique<SteeringSession>(*this);
    }

    std::optional<forevertas::EvaluationSample> Observe(
            const std::optional<PhysicsSandboxStateView> &,
            const PhysicsSandboxStateView &current) override {
        return forevertas::EvaluationSample{
                static_cast<double>(current.steering),
                static_cast<double>(current.timeMs),
                "steering"};
    }
};

class SteeringEvaluator final : public forevertas::IterationEvaluator {
public:
    forevertas::EvaluationPlan Plan(
            std::int64_t,
            std::int64_t,
            std::uint32_t) const override {
        return {10, 10};
    }

    std::unique_ptr<forevertas::IterationEvaluationSession>
    CreateSession() const override {
        return std::make_unique<SteeringSession>();
    }

    bool IsBetter(
            const forevertas::EvaluationSample &iteration,
            const forevertas::EvaluationSample &incumbent)
            const override {
        return iteration.score > incumbent.score;
    }
};

template<typename T, typename Error>
T Require(forevervalidator::DiscriminatedResult<T, Error> result,
          const char *operation) {
    if (!result) {
        throw std::runtime_error(std::string(operation) + " failed");
    }
    return std::move(result).Value();
}

PhysicsSandbox CreateEmptyInputSandbox(
        const char *packsDirectory,
        const char *replayPath) {
    const forevervalidator::ReplayIdentity identity{replayPath};
    const forevervalidator::AssetBytes replay = Require(
            forevertas::ReadReplayFileUtf8(replayPath, identity),
            "reading replay for auto-promote test");
    forevervalidator::experimental::PhysicsSandboxOptions options;
    options.backend = forevervalidator::SimulationBackend::Reference;
    options.tickDurationMs = forevertas::kSearchTickDurationMs;
    options.timelineMode = forevervalidator::experimental::
            PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs =
            forevertas::kDefaultSimulationHorizonMs;
    PhysicsSandbox sandbox = Require(
            forevervalidator::experimental::CreatePhysicsSandbox(
                    Require(
                            forevervalidator::OpenInstalledPackDirectory(
                                    packsDirectory),
                            "opening auto-promote Packs"),
                    options),
            "creating auto-promote sandbox");
    Require(sandbox.LoadReplay(
                    {replay.data(), replay.size()}, identity),
            "loading auto-promote replay");
    return sandbox;
}

bool CheckAutoPromoteSemantics(
        const char *packsDirectory,
        const char *replayPath) {
    SteeringEvaluator evaluator;
    forevertas::SearchRunControl control;
    control.iterationLimit = 3u;
    control.sampleBestTimeline = false;

    PhysicsSandbox fixedSandbox =
            CreateEmptyInputSandbox(packsDirectory, replayPath);
    IncrementingSteerMutator fixedMutator;
    const forevertas::SearchResult fixed =
            forevertas::BasicBruteForceSearch(false).Run(
                    {fixedSandbox,
                     forevertas::kSearchTickDurationMs,
                     fixedMutator,
                     evaluator,
                     &control});

    PhysicsSandbox promotedSandbox =
            CreateEmptyInputSandbox(packsDirectory, replayPath);
    IncrementingSteerMutator promotedMutator;
    const forevertas::SearchResult promoted =
            forevertas::BasicBruteForceSearch(true).Run(
                    {promotedSandbox,
                     forevertas::kSearchTickDurationMs,
                     promotedMutator,
                     evaluator,
                     &control});

    const std::vector<forevertas::AnalogInputState> fixedExpected{
            0, 0, 0};
    const std::vector<forevertas::AnalogInputState> promotedExpected{
            0, 4096, 8192};
    if (fixedMutator.observedBaselines != fixedExpected ||
        promotedMutator.observedBaselines != promotedExpected ||
        fixed.bestState.steering != 0.0625 ||
        promoted.bestState.steering != 0.1875 ||
        fixed.mutationImprovementCount != 1u ||
        promoted.mutationImprovementCount != 3u) {
        std::cerr
                << "auto-promote did not refine each mutation from the "
                   "current best inputs"
                << " fixed=";
        for (const auto value : fixedMutator.observedBaselines) {
            std::cerr << value << ",";
        }
        std::cerr << " promoted=";
        for (const auto value : promotedMutator.observedBaselines) {
            std::cerr << value << ",";
        }
        std::cerr << " states=" << fixed.bestState.steering << "/"
                  << promoted.bestState.steering
                  << " improvements="
                  << fixed.mutationImprovementCount << "/"
                  << promoted.mutationImprovementCount << '\n';
        return false;
    }
    return true;
}

bool CheckEquivalentResultPrefersFewerInputs(
        const char *packsDirectory,
        const char *replayPath) {
    PhysicsSandbox sandbox =
            CreateEmptyInputSandbox(packsDirectory, replayPath);
    std::vector<forevertas::SandboxInputEvent> inputs;
    PhysicsSandboxInputEvent first;
    first.timeMs = 10;
    first.action = forevertas::SandboxInputAction::Steer;
    first.value.kind = PhysicsSandboxInputValueKind::Analog;
    first.value.analog = 4096;
    inputs.push_back(first);
    PhysicsSandboxInputEvent second = first;
    second.timeMs = 20;
    second.value.analog = 8192;
    inputs.push_back(second);
    Require(sandbox.ReplaceInputs(inputs),
            "installing equivalent-result deletion baseline");

    DeleteLastInputMutator mutator;
    SteeringEvaluator evaluator;
    forevertas::SearchRunControl control;
    control.iterationLimit = 1u;
    control.sampleBestTimeline = false;
    const forevertas::SearchResult result =
            forevertas::BasicBruteForceSearch(false).Run(
                    {sandbox,
                     forevertas::kSearchTickDurationMs,
                     mutator,
                     evaluator,
                     &control});
    if (result.winnerSource != forevertas::SearchWinnerSource::Mutation ||
        result.winningIterationIndex != 0u ||
        result.bestInputs.size() != 1u ||
        result.mutationImprovementCount != 1u) {
        std::cerr
                << "equivalent result did not prefer fewer inputs: winner="
                << (result.winnerSource ==
                                    forevertas::SearchWinnerSource::Mutation
                            ? "mutation" : "baseline")
                << " inputs=" << result.bestInputs.size()
                << " improvements=" << result.mutationImprovementCount
                << '\n';
        return false;
    }
    return true;
}

bool CheckModifierWindowClampedToHorizon(
        const char *packsDirectory,
        const char *replayPath) {
    PhysicsSandbox sandbox =
            CreateEmptyInputSandbox(packsDirectory, replayPath);
    OversizedWindowMutator mutator;
    SteeringEvaluator evaluator;
    forevertas::SearchRunControl control;
    control.iterationLimit = 1u;
    control.sampleBestTimeline = false;
    const forevertas::SearchResult result =
            forevertas::BasicBruteForceSearch(false).Run(
                    {sandbox,
                     forevertas::kSearchTickDurationMs,
                     mutator,
                     evaluator,
                     &control});
    return result.iterations == 1u;
}

bool CheckStatisticsWithoutEligibleBest(
        const char *packsDirectory,
        const char *replayPath) {
    PhysicsSandbox sandbox =
            CreateEmptyInputSandbox(packsDirectory, replayPath);
    IncrementingSteerMutator mutator;
    SteeringEvaluator evaluator;
    const forevertas::ConditionCompileResult compiled =
            forevertas::CompileConditionScript("iterations > 100");
    if (!compiled.program || compiled.error) {
        throw std::runtime_error("could not compile statistics condition");
    }

    forevertas::SearchRunControl control;
    control.iterationLimit = 3u;
    control.sampleBestTimeline = false;
    std::uint64_t latestIterations = 0u;
    std::size_t statisticsUpdates = 0u;
    std::size_t bestUpdates = 0u;
    control.statisticsChanged =
            [&](const forevertas::SearchStatisticsUpdate &statistics) {
                latestIterations = statistics.iterations;
                ++statisticsUpdates;
            };
    control.liveChanged = [&](const forevertas::SearchLiveUpdate &) {
        ++bestUpdates;
    };

    bool rejectedWithoutBest = false;
    try {
        static_cast<void>(
                forevertas::BasicBruteForceSearch(false).Run(
                        {sandbox,
                         forevertas::kSearchTickDurationMs,
                         mutator,
                         evaluator,
                         &control,
                         1u,
                         false,
                         nullptr,
                         nullptr,
                         {},
                         forevertas::kDefaultSimulationHorizonMs,
                         &*compiled.program}));
    } catch (const std::runtime_error &error) {
        rejectedWithoutBest = std::string_view(error.what()) ==
                "no iteration satisfied the selected evaluation target";
    }

    if (!rejectedWithoutBest || statisticsUpdates < 2u ||
        latestIterations != 3u || bestUpdates != 0u) {
        std::cerr
                << "search statistics were suppressed without an eligible "
                   "best: statistics="
                << statisticsUpdates << " iterations=" << latestIterations
                << " best_updates=" << bestUpdates << '\n';
        return false;
    }
    return true;
}

#if FOREVERVALIDATOR_HAS_CUDA
bool CheckCudaAutoPromoteAcrossBatches(
        const char *packsDirectory,
        const char *replayPath) {
    forevertas::SearchRequest request{packsDirectory, replayPath};
    const forevertas::InputScriptParseResult parsed =
            forevertas::ParseInputScript(
                    forevertas::ExtractReplayInputScript(
                            packsDirectory, replayPath));
    if (!parsed) {
        throw std::runtime_error(*parsed.error);
    }
    request.baseInputCommands = parsed.commands;
    request.backend = forevertas::PhysicsBackend::Cuda;
    request.parallelSampleCount = 128u;
    request.evaluationTarget =
            forevertas::DefaultEvaluationTargetConfiguration();
    request.evaluationTarget.id = forevertas::kPointTargetEvaluationId;
    request.evaluationTarget.settings = {
            {"minTimeMs", "1000"},
            {"maxTimeMs", "6000"},
            {"x", "0"},
            {"y", "0"},
            {"z", "0"}};
    request.searchAlgorithm.settings["autoPromoteBest"] = "true";

    forevertas::SearchRunControl control;
    control.iterationLimit = 256u;
    control.sampleBestTimeline = false;
    const forevertas::SearchResult result =
            forevertas::RunSearch(request, &control);
    const bool mutationWon =
            result.winnerSource ==
            forevertas::SearchWinnerSource::Mutation;
    if (result.iterations != 256u ||
        result.mutationImprovementCount == 0u ||
        mutationWon != (result.mutationImprovementCount > 0u) ||
        result.bestInputs.empty()) {
        std::cerr
                << "CUDA auto-promote lost its global winner across "
                   "multiple batches: improvements="
                << result.mutationImprovementCount << '\n';
        return false;
    }
    return true;
}
#endif

bool RunBackend(const char *packsDirectory,
                const char *replayPath,
                forevertas::PhysicsBackend backend) {
#if FOREVERVALIDATOR_HAS_CUDA
        const bool asynchronousImprovementSampling =
                backend == forevertas::PhysicsBackend::Cuda;
#else
        constexpr bool asynchronousImprovementSampling = false;
#endif
        constexpr std::uint64_t iterationsBeforeStop = 64u;
        bool stopRequested = false;
        bool sawLiveBest = false;
        bool sawFinalSampling = false;
        bool improvementTimelineInvalid = false;
        bool sampledBaseline = false;
        std::uint64_t lastSampledImprovement = 0u;
        std::size_t sampledMutationTimelineCount = 0u;
        std::mutex sampledTimelineMutex;
        std::chrono::steady_clock::duration previousElapsed{};
        std::size_t liveUpdateCount = 0u;
        forevertas::SearchRunControl control;
        control.stopRequested = [&stopRequested]() {
            return stopRequested;
        };
        const auto observeImprovementTimeline =
                [&](const forevertas::SearchLiveUpdate &live) {
                    std::lock_guard<std::mutex> guard(
                            sampledTimelineMutex);
                    if (live.bestTimeline.empty()) {
                        improvementTimelineInvalid = true;
                        return;
                    }
                    const bool baselineTimeline =
                            live.winnerSource ==
                                    forevertas::SearchWinnerSource::Baseline &&
                            !sampledBaseline &&
                            live.mutationImprovementCount == 0u;
                    const bool mutationTimeline =
                            live.winnerSource ==
                                    forevertas::SearchWinnerSource::Mutation &&
                            live.mutationImprovementCount >
                                    lastSampledImprovement;
                    const bool completeTimeline =
                            (baselineTimeline || mutationTimeline) &&
                            live.bestTimeline.front().timeMs == 0 &&
                            (live.bestTimeline.back().raceCompleted ||
                             live.bestTimeline.back().timeMs ==
                                     forevertas::
                                             kDefaultSimulationHorizonMs);
                    bool everyTick = true;
                    for (std::size_t index = 1u;
                         index < live.bestTimeline.size();
                         ++index) {
                        everyTick &=
                                live.bestTimeline[index].timeMs -
                                        live.bestTimeline[index - 1u].timeMs ==
                                10;
                    }
                    improvementTimelineInvalid |=
                            !completeTimeline || !everyTick;
                    if (baselineTimeline) {
                        sampledBaseline = true;
                    } else if (mutationTimeline) {
                        lastSampledImprovement =
                                live.mutationImprovementCount;
                        ++sampledMutationTimelineCount;
                    }
                };
        control.liveChanged = [&](const forevertas::SearchLiveUpdate &live) {
            if (sawFinalSampling) {
                std::cerr << "live search update arrived after final sampling started\n";
                return;
            }
            sawLiveBest |= !live.bestInputs.empty();
            if (!live.bestTimeline.empty()) {
                if (asynchronousImprovementSampling) {
                    std::lock_guard<std::mutex> guard(
                            sampledTimelineMutex);
                    improvementTimelineInvalid = true;
                } else {
                    observeImprovementTimeline(live);
                }
            }
            if (liveUpdateCount != 0u && live.elapsed < previousElapsed) {
                std::cerr << "live elapsed time moved backwards\n";
            }
            previousElapsed = live.elapsed;
            ++liveUpdateCount;
            if (live.iterations >= iterationsBeforeStop) {
                stopRequested = true;
            }
        };
        if (asynchronousImprovementSampling) {
            control.improvementTimelineSampled =
                    observeImprovementTimeline;
        }
        control.progressChanged = [&sawFinalSampling](
                                          const forevertas::SearchProgress
                                                  &progress) {
            sawFinalSampling |= progress.stage ==
                    forevertas::SearchProgressStage::FinalSampling;
        };
        control.reuseLoadedSandbox = true;
        forevertas::SearchRequest request{packsDirectory, replayPath};
        request.searchAlgorithm.settings["autoPromoteBest"] = "true";
        const forevertas::InputScriptParseResult parsed =
                forevertas::ParseInputScript(
                        forevertas::ExtractReplayInputScript(
                                packsDirectory, replayPath));
        if (!parsed) {
            throw std::runtime_error(*parsed.error);
        }
        request.baseInputCommands = parsed.commands;
        request.backend = backend;
#if FOREVERVALIDATOR_HAS_CUDA
        if (backend == forevertas::PhysicsBackend::Cuda) {
            request.parallelSampleCount = 256u;
        }
#endif
        const forevertas::SearchResult result =
                forevertas::RunSearch(request, &control);
        const bool mutationWon =
                result.winnerSource ==
                forevertas::SearchWinnerSource::Mutation;
        if (mutationWon != (result.mutationImprovementCount > 0u)) {
            std::cerr << "winner and mutation improvement count disagree\n";
            return false;
        }
        if (!stopRequested || result.iterations < iterationsBeforeStop) {
            std::cerr << "search returned before the stop request\n";
            return false;
        }
        if (!sawLiveBest || liveUpdateCount < 2u) {
            std::cerr << "search did not publish live updates while running\n";
            return false;
        }
        {
            std::lock_guard<std::mutex> guard(sampledTimelineMutex);
            if (improvementTimelineInvalid || !sampledBaseline ||
                (result.mutationImprovementCount > 0u) !=
                        (sampledMutationTimelineCount > 0u) ||
                (result.mutationImprovementCount > 0u &&
                 lastSampledImprovement !=
                         result.mutationImprovementCount)) {
                std::cerr
                        << "best-run improvements did not publish complete "
                           "timelines\n";
                return false;
            }
        }
        if (result.bestInputs.empty()) {
            std::cerr << "best input timeline was not retained\n";
            return false;
        }
        for (const forevertas::SandboxInputEvent &event :
             result.bestInputs) {
            if (event.value.kind == forevervalidator::experimental::
                            PhysicsSandboxInputValueKind::Analog &&
                !forevervalidator::IsAnalogInputStateValid(
                        event.value.analog)) {
                std::cerr << "best inputs contain an out-of-range analog state\n";
                return false;
            }
        }
        const std::string inputScript =
                forevertas::FormatInputScript(result.bestInputs);
        if (inputScript.rfind("0.00 ", 0u) != 0u ||
            inputScript.find(" release ") != std::string::npos ||
            inputScript.find(" rel ") == std::string::npos) {
            std::cerr << "best inputs were not exported as an input script\n";
            return false;
        }
        if (!sawFinalSampling || result.bestTimeline.empty()) {
            std::cerr << "best run was not sampled after Stop\n";
            return false;
        }
        if (result.bestTimeline.front().timeMs != 0 ||
            (!result.bestTimeline.back().raceCompleted &&
             result.bestTimeline.back().timeMs !=
                     forevertas::kDefaultSimulationHorizonMs)) {
            std::cerr << "best run sampling did not reach completion or the "
                         "Simulation horizon\n";
            return false;
        }
        for (std::size_t index = 1u;
             index < result.bestTimeline.size();
             ++index) {
            if (result.bestTimeline[index].timeMs -
                        result.bestTimeline[index - 1u].timeMs !=
                10) {
                std::cerr << "best run was not sampled every tick\n";
                return false;
            }
        }
        const double searchSeconds =
                std::chrono::duration<double>(previousElapsed).count();
        const double iterationsPerSecond = searchSeconds > 0.0
                ? static_cast<double>(result.iterations) / searchSeconds
                : 0.0;
        std::cout << "backend=" << forevertas::PhysicsBackendId(backend)
                  << " winner="
                  << (mutationWon ? "Mutation" : "Baseline")
                  << " score=" << result.bestScore
                  << " improvements="
                  << result.mutationImprovementCount
                  << " iteration="
                  << (result.winningIterationIndex
                              ? std::to_string(
                                        *result.winningIterationIndex + 1u)
                              : std::string("none"))
                  << " iterations=" << result.iterations
                  << " iterations_per_second=" << iterationsPerSecond
                  << " inputs=" << result.bestInputs.size()
                  << " frames=" << result.bestTimeline.size() << '\n';
        return true;
}

bool CheckStuntTargetBackend(
        const char *packsDirectory,
        const char *replayPath,
        forevertas::PhysicsBackend backend) {
    const forevertas::InputScriptParseResult parsed =
            forevertas::ParseInputScript(
                    forevertas::ExtractReplayInputScript(
                            packsDirectory, replayPath));
    if (!parsed) {
        throw std::runtime_error(*parsed.error);
    }

    forevertas::SearchRunControl control;
    control.iterationLimit = 0u;
    control.sampleBestTimeline = false;
    forevertas::SearchRequest request{packsDirectory, replayPath};
    request.backend = backend;
    request.baseInputCommands = parsed.commands;
#if FOREVERVALIDATOR_HAS_CUDA
    if (backend == forevertas::PhysicsBackend::Cuda) {
    }
#endif
    request.evaluationTarget = {
            forevertas::kStuntPointsEvaluationId,
            {{"targetTimeMs", "6000"}}};
    const forevertas::SearchResult result =
            forevertas::RunSearch(request, &control);
    const bool valid =
            result.bestEvaluationTimeMs == 6000.0 &&
            result.bestState.timeMs == 6000u &&
            result.bestScore ==
                    static_cast<double>(
                            result.bestState.stuntsScore.value_or(0u)) &&
            result.bestEvaluationDescription.rfind(
                    "Stunt points: ", 0u) == 0u;
    if (!valid) {
        std::cerr
                << "stunt target did not observe the configured deadline "
                << "with backend "
                << forevertas::PhysicsBackendId(backend)
                << " (evaluation=" << result.bestEvaluationTimeMs
                << ", state=" << result.bestState.timeMs << ")\n";
    }
    return valid;
}

bool CheckMultiThreadedCpuBackend(
        const char *packsDirectory,
        const char *replayPath) {
    const forevertas::InputScriptParseResult parsed =
            forevertas::ParseInputScript(
                    forevertas::ExtractReplayInputScript(
                            packsDirectory, replayPath));
    if (!parsed) {
        throw std::runtime_error(*parsed.error);
    }

    forevertas::SearchRequest serialRequest{
            packsDirectory, replayPath};
    serialRequest.backend =
            forevertas::PhysicsBackend::OptimizedCpu;
    serialRequest.baseInputCommands = parsed.commands;
    forevertas::SearchRunControl serialControl;
    serialControl.iterationLimit = 6u;
    serialControl.evaluationEndTimeLimitMs = 1020;
    serialControl.sampleBestTimeline = false;
    const forevertas::SearchResult serial =
            forevertas::RunSearch(serialRequest, &serialControl);

    forevertas::SearchRequest parallelRequest = serialRequest;
    parallelRequest.backend =
            forevertas::PhysicsBackend::MultiThreadedCpu;
    parallelRequest.parallelSampleCount = 3u;
    forevertas::SearchRunControl parallelControl = serialControl;
    const std::thread::id callerThread = std::this_thread::get_id();
    std::uint64_t previousIterations = 0u;
    std::size_t liveUpdateCount = 0u;
    bool aggregateInvalid = false;
    parallelControl.liveChanged =
            [&](const forevertas::SearchLiveUpdate &live) {
                aggregateInvalid |=
                        std::this_thread::get_id() != callerThread ||
                        live.iterations < previousIterations ||
                        live.iterations > 6u;
                previousIterations = live.iterations;
                ++liveUpdateCount;
            };
    const forevertas::SearchResult parallel =
            forevertas::RunSearch(parallelRequest, &parallelControl);
    const bool sameWinner =
            parallel.bestScore == serial.bestScore &&
            parallel.bestEvaluationTimeMs ==
                    serial.bestEvaluationTimeMs &&
            parallel.winnerSource == serial.winnerSource &&
            parallel.winningIterationIndex ==
                    serial.winningIterationIndex &&
            forevertas::FormatInputScript(parallel.bestInputs) ==
                    forevertas::FormatInputScript(serial.bestInputs);
    if (parallel.iterations != 6u || liveUpdateCount == 0u ||
        previousIterations != 6u || aggregateInvalid ||
        !sameWinner ||
        (parallel.winnerSource ==
                 forevertas::SearchWinnerSource::Mutation &&
         parallel.mutationImprovementCount == 0u)) {
        std::cerr
                << "multi-threaded CPU did not aggregate the same six "
                   "independent candidates as serial optimized CPU\n";
        return false;
    }

    forevertas::SearchRequest promotedParallelRequest =
            parallelRequest;
    promotedParallelRequest.searchAlgorithm.settings[
            "autoPromoteBest"] = "true";
    const forevertas::SearchResult promotedParallel =
            forevertas::RunSearch(
                    promotedParallelRequest, &serialControl);
    if (promotedParallel.iterations != 6u ||
        promotedParallel.bestInputs.empty()) {
        std::cerr
                << "multi-threaded CPU did not run with auto-promote "
                   "enabled\n";
        return false;
    }

    bool stop = true;
    forevertas::SearchRunControl stoppedControl;
    stoppedControl.stopRequested = [&]() { return stop; };
    stoppedControl.sampleBestTimeline = false;
    const forevertas::SearchResult stopped =
            forevertas::RunSearch(parallelRequest, &stoppedControl);
    if (stopped.iterations != 0u) {
        std::cerr
                << "multi-threaded CPU ignored a stop before mutations\n";
        return false;
    }

    parallelRequest.parallelSampleCount = 0u;
    try {
        static_cast<void>(
                forevertas::RunSearch(
                        parallelRequest, &serialControl));
        std::cerr << "multi-threaded CPU accepted zero workers\n";
        return false;
    } catch (const std::invalid_argument &) {
    }
    parallelRequest.parallelSampleCount = 2u;
    forevertas::SearchRunControl cancelledControl;
    cancelledControl.cancellationRequested = []() { return true; };
    try {
        static_cast<void>(
                forevertas::RunSearch(
                        parallelRequest, &cancelledControl));
        std::cerr
                << "multi-threaded CPU ignored startup cancellation\n";
        return false;
    } catch (const forevertas::SearchCancelled &) {
    }

    forevertas::SearchRunControl throwingCallbackControl =
            serialControl;
    throwingCallbackControl.liveChanged =
            [](const forevertas::SearchLiveUpdate &) {
                throw std::runtime_error(
                        "expected aggregate callback failure");
            };
    try {
        static_cast<void>(
                forevertas::RunSearch(
                        parallelRequest, &throwingCallbackControl));
        std::cerr
                << "multi-threaded CPU swallowed an aggregate callback "
                   "failure\n";
        return false;
    } catch (const std::runtime_error &error) {
        if (std::string(error.what()) !=
            "expected aggregate callback failure") {
            throw;
        }
    }
    return true;
}

bool CheckCachedScriptIsolation(const char *packsDirectory,
                                const char *replayPath) {
    const std::string replayScript =
            forevertas::ExtractReplayInputScript(
                    packsDirectory, replayPath);
    forevertas::InputScriptParseResult parsed =
            forevertas::ParseInputScript(replayScript);
    if (!parsed) {
        throw std::runtime_error(*parsed.error);
    }

    forevertas::SearchRunControl control;
    control.iterationLimit = 0u;
    control.reuseLoadedSandbox = true;
    control.sampleBestTimeline = false;
    forevertas::SearchRequest request{packsDirectory, replayPath};
    request.baseInputCommands = parsed.commands;
    const forevertas::SearchResult first =
            forevertas::RunSearch(request, &control);

    request.baseInputCommands.clear();
    const forevertas::SearchResult empty =
            forevertas::RunSearch(request, &control);

    request.baseInputCommands = parsed.commands;
    const forevertas::SearchResult restored =
            forevertas::RunSearch(request, &control);
    const std::string firstScript =
            forevertas::FormatInputScript(first.bestInputs);
    const std::string emptyScript =
            forevertas::FormatInputScript(empty.bestInputs);
    const std::string restoredScript =
            forevertas::FormatInputScript(restored.bestInputs);
    if (firstScript.empty() || !emptyScript.empty() ||
        firstScript != restoredScript) {
        std::cerr << "cached searches leaked base scripts between requests\n";
        return false;
    }
    return true;
}

bool CheckCachedHorizonIsolation(const char *packsDirectory,
                                 const char *replayPath) {
    forevertas::SearchRequest request{packsDirectory, replayPath};
    request.backend = forevertas::PhysicsBackend::OptimizedCpu;
    request.modifiers.front().settings["minTimeMs"] = "0";
    request.modifiers.front().settings["maxTimeMs"] = "900";
    request.evaluationTarget.settings["minTimeMs"] = "1000";
    request.evaluationTarget.settings["maxTimeMs"] = "1000";
    request.simulationHorizonMs = 1000u;

    forevertas::SearchRunControl control;
    control.iterationLimit = 0u;
    const forevertas::SearchResult shortRun =
            forevertas::RunSearch(request, &control);
    request.simulationHorizonMs = 1200u;
    const forevertas::SearchResult longRun =
            forevertas::RunSearch(request, &control);
    return !shortRun.bestTimeline.empty() &&
            !longRun.bestTimeline.empty() &&
            shortRun.bestTimeline.back().timeMs == 1000u &&
            longRun.bestTimeline.back().timeMs == 1200u;
}

bool CheckKeyboardSteeringBaseline(const char *packsDirectory,
                                   const char *replayPath) {
    const forevertas::InputScriptParseResult parsed =
            forevertas::ParseInputScript(
                    "0.00 press left\n"
                    "0.00 press right\n"
                    "0.10 rel left\n"
                    "0.20 steer -32768\n"
                    "0.30 press left\n"
                    "0.40 rel left\n"
                    "0.50 rel right");
    if (!parsed) {
        throw std::runtime_error(*parsed.error);
    }

    forevertas::SearchRunControl control;
    control.iterationLimit = 0u;
    control.reuseLoadedSandbox = true;
    control.sampleBestTimeline = false;
    forevertas::SearchRequest request{packsDirectory, replayPath};
    request.baseInputCommands = parsed.commands;
    const forevertas::SearchResult result =
            forevertas::RunSearch(request, &control);
    const std::string script =
            forevertas::FormatInputScript(result.bestInputs);
    const std::string expected =
            "0.00 steer -65536\n"
            "0.10 steer 65536\n"
            "0.20 steer -32768\n"
            "0.30 steer -65536\n"
            "0.40 steer 65536\n"
            "0.50 steer 0";
    if (script != expected) {
        std::cerr << "keyboard steering baseline was not converted exactly\n"
                  << "expected:\n" << expected << "\nactual:\n"
                  << script << '\n';
        return false;
    }
    return true;
}

bool CheckKeyboardSteeringPhysicsParity(const char *packsDirectory,
                                        const char *replayPath) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;

    const ReplayIdentity identity{replayPath};
    const AssetBytes replay = Require(
            forevertas::ReadReplayFileUtf8(replayPath, identity),
            "reading replay for keyboard parity");
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::Reference;
    options.tickDurationMs = forevertas::kSearchTickDurationMs;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs =
            forevertas::kDefaultSimulationHorizonMs;
    PhysicsSandbox keyboard = Require(
            CreatePhysicsSandbox(
                    Require(OpenInstalledPackDirectory(packsDirectory),
                            "opening keyboard parity Packs"),
                    options),
            "creating keyboard parity sandbox");
    PhysicsSandbox analog = Require(
            CreatePhysicsSandbox(
                    Require(OpenInstalledPackDirectory(packsDirectory),
                            "opening analog parity Packs"),
                    options),
            "creating analog parity sandbox");
    Require(keyboard.LoadReplay({replay.data(), replay.size()}, identity),
            "loading keyboard parity replay");
    Require(analog.LoadReplay({replay.data(), replay.size()}, identity),
            "loading analog parity replay");

    const forevertas::InputScriptParseResult parsed =
            forevertas::ParseInputScript(
                    "0.00 press left\n"
                    "0.00 press right\n"
                    "0.10 rel left\n"
                    "0.20 steer -32768\n"
                    "0.20 press right\n"
                    "0.30 press left\n"
                    "0.40 rel left\n"
                    "0.50 rel right\n"
                    "0.50 steer 500\n"
                    "0.60 steer 656");
    if (!parsed) {
        throw std::runtime_error(*parsed.error);
    }
    const std::vector<forevertas::SandboxInputEvent> replayInputs =
            Require(keyboard.ReadInputs(), "reading keyboard parity inputs");
    const forevertas::InputScriptBaselineResult materialized =
            forevertas::BuildInputScriptBaseline(
                    replayInputs,
                    parsed.commands,
                    forevertas::kSearchTickDurationMs);
    if (!materialized) {
        throw std::runtime_error(*materialized.error);
    }
    std::vector<forevertas::SandboxInputEvent> converted =
            materialized.events;
    forevertas::ConvertKeyboardSteeringToAnalog(converted);
    Require(keyboard.ReplaceInputs(materialized.events),
            "applying keyboard parity inputs");
    Require(analog.ReplaceInputs(std::move(converted)),
            "applying analog parity inputs");

    for (std::uint32_t tick = 0u; tick <= 70u; ++tick) {
        const PhysicsSandboxStateView keyboardState =
                Require(keyboard.ReadState(), "reading keyboard parity state");
        const PhysicsSandboxStateView analogState =
                Require(analog.ReadState(), "reading analog parity state");
        const bool equal =
                keyboardState.timeMs == analogState.timeMs &&
                keyboardState.steering == analogState.steering &&
                keyboardState.accelerate == analogState.accelerate &&
                keyboardState.brake == analogState.brake &&
                keyboardState.car.position.x == analogState.car.position.x &&
                keyboardState.car.position.y == analogState.car.position.y &&
                keyboardState.car.position.z == analogState.car.position.z &&
                keyboardState.car.linearSpeed.x ==
                        analogState.car.linearSpeed.x &&
                keyboardState.car.linearSpeed.y ==
                        analogState.car.linearSpeed.y &&
                keyboardState.car.linearSpeed.z ==
                        analogState.car.linearSpeed.z &&
                keyboardState.stuntsScore == analogState.stuntsScore;
        if (!equal) {
            std::cerr << "keyboard and analog simulations diverged at tick "
                      << tick << '\n';
            return false;
        }
        if (tick != 70u) {
            Require(keyboard.AdvanceTicks(1u),
                    "advancing keyboard parity sandbox");
            Require(analog.AdvanceTicks(1u),
                    "advancing analog parity sandbox");
        }
    }
    return true;
}

bool SameSandboxState(const PhysicsSandboxStateView &left,
                      const PhysicsSandboxStateView &right) {
    return left.tick == right.tick && left.timeMs == right.timeMs &&
            left.accelerate == right.accelerate &&
            left.brake == right.brake &&
            left.steering == right.steering &&
            left.car.position.x == right.car.position.x &&
            left.car.position.y == right.car.position.y &&
            left.car.position.z == right.car.position.z &&
            left.car.linearSpeed.x == right.car.linearSpeed.x &&
            left.car.linearSpeed.y == right.car.linearSpeed.y &&
            left.car.linearSpeed.z == right.car.linearSpeed.z &&
            left.car.angularSpeed.x == right.car.angularSpeed.x &&
            left.car.angularSpeed.y == right.car.angularSpeed.y &&
            left.car.angularSpeed.z == right.car.angularSpeed.z &&
            left.checkpointsCollected == right.checkpointsCollected &&
            left.completedLaps == right.completedLaps &&
            left.raceCompleted == right.raceCompleted &&
            left.stuntsScore == right.stuntsScore;
}

bool CheckSandboxCloneAndWindowParity(
        const char *packsDirectory,
        const char *replayPath) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    const ReplayIdentity identity{replayPath};
    const AssetBytes replay = Require(
            forevertas::ReadReplayFileUtf8(replayPath, identity),
            "reading clone parity replay");
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    options.tickDurationMs = forevertas::kSearchTickDurationMs;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs =
            forevertas::kDefaultSimulationHorizonMs;
    PhysicsSandbox source = Require(
            CreatePhysicsSandbox(
                    Require(OpenInstalledPackDirectory(packsDirectory),
                            "opening clone parity Packs"),
                    options),
            "creating clone parity sandbox");
    Require(source.LoadReplay({replay.data(), replay.size()}, identity),
            "loading clone parity replay");
    const std::vector<PhysicsSandboxInputEvent> canonicalInputs = Require(
            source.ReadInputs(), "reading clone parity canonical inputs");
    const forevertas::InputScriptParseResult parsed =
            forevertas::ParseInputScript(
                    forevertas::ExtractReplayInputScript(
                            packsDirectory, replayPath));
    if (!parsed) throw std::runtime_error(*parsed.error);
    std::vector<forevertas::ParsedInputCommand> commands = parsed.commands;
    forevertas::ParsedInputCommand lateInput;
    lateInput.userTimeMs =
            forevertas::kDefaultSimulationHorizonMs + 1000;
    lateInput.action = forevertas::SandboxInputAction::Steer;
    lateInput.value.kind = PhysicsSandboxInputValueKind::Analog;
    lateInput.value.analog = 12345;
    lateInput.sourceLine = parsed.commands.size() + 1u;
    commands.push_back(lateInput);
    forevertas::InputScriptBaselineResult baselineResult =
            forevertas::BuildInputScriptBaseline(
                    canonicalInputs,
                    commands,
                    forevertas::kSearchTickDurationMs);
    if (!baselineResult) throw std::runtime_error(*baselineResult.error);
    if (baselineResult.events.empty() ||
        baselineResult.events.back().timeMs <=
                static_cast<std::int64_t>(
                        forevertas::kDefaultSimulationHorizonMs)) {
        std::cerr << "input beyond the Simulation horizon was not retained\n";
        return false;
    }
    forevertas::ConvertKeyboardSteeringToAnalog(baselineResult.events);
    Require(source.ReplaceInputs(baselineResult.events),
            "applying clone parity baseline");

    PhysicsSandbox full = Require(
            ClonePhysicsSandbox(source), "cloning full parity sandbox");
    PhysicsSandbox window = Require(
            ClonePhysicsSandbox(source), "cloning window parity sandbox");
    const PhysicsSandboxStateView sourceInitial = Require(
            source.ReadState(), "reading source clone state");
    if (!SameSandboxState(
                sourceInitial,
                Require(full.ReadState(), "reading full clone state")) ||
        !SameSandboxState(
                sourceInitial,
                Require(window.ReadState(), "reading window clone state"))) {
        std::cerr << "cloned sandbox did not preserve its source state\n";
        return false;
    }

    forevertas::MutationWindowPatch patch;
    patch.minimumTimeMs = 0;
    patch.maximumTimeMs = 1000;
    for (const PhysicsSandboxInputEvent &event : baselineResult.events) {
        if (event.timeMs >= patch.minimumTimeMs &&
            event.timeMs <= patch.maximumTimeMs) {
            patch.events.push_back(event);
        }
    }
    const auto steering = std::find_if(
            patch.events.begin(), patch.events.end(),
            [](const PhysicsSandboxInputEvent &event) {
                return event.action ==
                               forevertas::SandboxInputAction::Steer &&
                        event.value.kind ==
                               PhysicsSandboxInputValueKind::Analog;
            });
    if (steering == patch.events.end()) {
        PhysicsSandboxInputEvent inserted;
        inserted.timeMs = 500;
        inserted.action = forevertas::SandboxInputAction::Steer;
        inserted.value.kind = PhysicsSandboxInputValueKind::Analog;
        inserted.value.analog = 12345;
        patch.events.push_back(inserted);
    } else {
        steering->timeMs = std::min<std::int32_t>(
                steering->timeMs + 10, 1000);
        steering->value.analog = forevertas::SaturateAnalogInputState(
                static_cast<std::int64_t>(steering->value.analog) + 12345);
    }
    forevertas::NormalizeInputEvents(
            patch.events, forevertas::kSearchTickDurationMs);
    const std::vector<PhysicsSandboxInputEvent> expectedInputs =
            forevertas::ApplyInputWindowPatch(
                    baselineResult.events, patch);
    Require(full.ReplaceInputs(expectedInputs),
            "applying full clone parity inputs");
    auto windowReplaced = window.ReplaceInputWindow(
            patch.minimumTimeMs,
            patch.maximumTimeMs,
            patch.events);
    if (!windowReplaced) {
        std::cerr << "applying window clone parity inputs failed: "
                  << windowReplaced.Error().diagnostic << '\n';
        return false;
    }
    if (forevertas::FormatInputScript(Require(
                full.ReadInputs(), "reading full parity inputs")) !=
            forevertas::FormatInputScript(Require(
                window.ReadInputs(), "reading window parity inputs")) ||
        forevertas::FormatInputScript(Require(
                source.ReadInputs(), "reading untouched source inputs")) !=
            forevertas::FormatInputScript(baselineResult.events)) {
        std::cerr << "window replacement did not preserve input semantics\n";
        return false;
    }

    std::optional<PhysicsSandboxState> savedWindowState;
    for (std::uint32_t tick = 0u; tick <= 200u; ++tick) {
        const PhysicsSandboxStateView fullState = Require(
                full.ReadState(), "reading full parity state");
        const PhysicsSandboxStateView windowState = Require(
                window.ReadState(), "reading window parity state");
        if (!SameSandboxState(fullState, windowState)) {
            std::cerr << "window control overlay diverged at tick "
                      << tick << '\n';
            return false;
        }
        if (tick == 50u) {
            savedWindowState = Require(
                    window.CaptureState(),
                    "capturing window overlay state");
        }
        if (tick != 200u) {
            Require(full.AdvanceTicks(1u),
                    "advancing full parity sandbox");
            Require(window.AdvanceTicks(1u),
                    "advancing window parity sandbox");
        }
    }
    if (!savedWindowState) return false;
    const PhysicsSandboxStateView restored = Require(
            window.RestoreState(*savedWindowState),
            "restoring window overlay state");
    return restored.timeMs == 500u;
}

// Replacing a window of inputs must give the run of the whole new input list,
// also when analog and digital inputs of the same control follow each other:
// a later analog event does not release a key, it only hides it until the next
// key event.
bool CheckMixedInputWindowParity(const char *packsDirectory,
                                 const char *replayPath) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    using Action = PhysicsSandboxInputAction;
    const ReplayIdentity identity{replayPath};
    const AssetBytes replay = Require(
            forevertas::ReadReplayFileUtf8(replayPath, identity),
            "reading mixed-input replay");
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    options.tickDurationMs = forevertas::kSearchTickDurationMs;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = 3000u;
    PhysicsSandbox source = Require(
            CreatePhysicsSandbox(
                    Require(OpenInstalledPackDirectory(packsDirectory),
                            "opening mixed-input Packs"),
                    options),
            "creating mixed-input sandbox");
    Require(source.LoadReplay({replay.data(), replay.size()}, identity),
            "loading mixed-input replay");
    std::vector<PhysicsSandboxInputEvent> beforeStart;
    for (const PhysicsSandboxInputEvent &event : Require(
                 source.ReadInputs(), "reading mixed-input canonical inputs")) {
        if (event.timeMs <= 0 && event.action == Action::RaceRunning) {
            beforeStart.push_back(event);
        }
    }

    const auto press = [](std::int32_t timeMs, Action action) {
        PhysicsSandboxInputEvent event;
        event.timeMs = timeMs;
        event.action = action;
        event.value.kind = PhysicsSandboxInputValueKind::Switch;
        event.value.switchState = PhysicsSandboxSwitchState::Pressed;
        return event;
    };
    const auto analog = [](std::int32_t timeMs, Action action, int value) {
        PhysicsSandboxInputEvent event;
        event.timeMs = timeMs;
        event.action = action;
        event.value.kind = PhysicsSandboxInputValueKind::Analog;
        event.value.analog = value;
        return event;
    };
    struct Case {
        const char *name;
        std::vector<PhysicsSandboxInputEvent> base;
        std::vector<PhysicsSandboxInputEvent> window;
    };
    // Each window is 100 to 300 ms.
    const std::vector<Case> cases{
            {"accelerate key before analog gas",
             {press(100, Action::Accelerate), analog(600, Action::Gas, -30000),
              press(1200, Action::Brake)},
             {}},
            {"analog gas before the accelerate key",
             {analog(100, Action::Gas, -30000), press(600, Action::Accelerate),
              analog(1200, Action::Gas, 0), press(1500, Action::Brake)},
             {analog(200, Action::Gas, 30000)}},
            {"left key before analog steering",
             {press(100, Action::SteerLeft), press(150, Action::Accelerate),
              analog(600, Action::Steer, 20000),
              press(1200, Action::SteerRight)},
             {press(150, Action::Accelerate)}},
    };
    for (const Case &entry : cases) {
        std::vector<PhysicsSandboxInputEvent> base = beforeStart;
        base.insert(base.end(), entry.base.begin(), entry.base.end());
        std::vector<PhysicsSandboxInputEvent> changed = beforeStart;
        changed.insert(changed.end(), entry.window.begin(), entry.window.end());
        for (const PhysicsSandboxInputEvent &event : entry.base) {
            if (event.timeMs > 300) changed.push_back(event);
        }
        Require(source.ReplaceInputs(base), "applying mixed base inputs");
        PhysicsSandbox full = Require(
                ClonePhysicsSandbox(source), "cloning full mixed sandbox");
        PhysicsSandbox window = Require(
                ClonePhysicsSandbox(source), "cloning window mixed sandbox");
        Require(full.ReplaceInputs(changed), "applying whole mixed inputs");
        Require(window.ReplaceInputWindow(100, 300, entry.window),
                "applying mixed input window");
        for (std::uint32_t tick = 0u; tick < 300u; ++tick) {
            const PhysicsSandboxStateView fullState = Require(
                    full.AdvanceTicks(1u), "advancing full mixed sandbox");
            const PhysicsSandboxStateView windowState = Require(
                    window.AdvanceTicks(1u), "advancing window mixed sandbox");
            if (!SameSandboxState(fullState, windowState)) {
                std::cerr << "replaced window ran other controls than its "
                             "inputs (" << entry.name << ") at "
                          << fullState.timeMs << " ms\n";
                return false;
            }
        }
    }
    return true;
}

bool CheckResizableCanonicalHorizon(const char *packsDirectory,
                                    const char *replayPath) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    const ReplayIdentity identity{replayPath};
    const AssetBytes replay = Require(
            forevertas::ReadReplayFileUtf8(replayPath, identity),
            "reading resizable-horizon replay");
    const auto create = [&](std::uint32_t horizonMs) {
        PhysicsSandboxOptions options;
        options.backend = SimulationBackend::OptimizedCpu;
        options.tickDurationMs = forevertas::kSearchTickDurationMs;
        options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
        options.simulationHorizonMs = horizonMs;
        PhysicsSandbox sandbox = Require(
                CreatePhysicsSandbox(
                        Require(OpenInstalledPackDirectory(packsDirectory),
                                "opening resizable-horizon Packs"),
                        options),
                "creating resizable-horizon sandbox");
        Require(sandbox.LoadReplay({replay.data(), replay.size()}, identity),
                "loading resizable-horizon replay");
        return sandbox;
    };

    PhysicsSandbox resized = create(6000u);
    const PhysicsSandboxState initial = Require(
            resized.CaptureState(), "capturing resizable initial state");
    Require(resized.AdvanceTicks(200u),
            "advancing to resizable snapshot");
    const PhysicsSandboxState snapshot = Require(
            resized.CaptureState(), "capturing resizable snapshot");
    Require(resized.SetSimulationHorizonMs(8000u),
            "extending canonical horizon");
    const PhysicsSandboxStateView restoredExtended = Require(
            resized.RestoreState(snapshot),
            "restoring snapshot after extending horizon");
    if (restoredExtended.timeMs != 2000u) {
        std::cerr << "extended-horizon snapshot restored at wrong time\n";
        return false;
    }
    const PhysicsSandboxStateView extended = Require(
            resized.AdvanceTicks(600u),
            "advancing extended canonical horizon");
    PhysicsSandbox freshExtended = create(8000u);
    const PhysicsSandboxStateView expectedExtended = Require(
            freshExtended.AdvanceTicks(800u),
            "advancing fresh extended horizon");
    if (!SameSandboxState(extended, expectedExtended)) {
        std::cerr << "extended cached simulation diverged from a fresh run\n";
        return false;
    }

    const auto invalidShrink = resized.SetSimulationHorizonMs(4000u);
    if (invalidShrink) {
        std::cerr << "horizon shrank behind the simulation cursor\n";
        return false;
    }
    Require(resized.RestoreState(initial),
            "restoring initial state before shrinking horizon");
    Require(resized.SetSimulationHorizonMs(4000u),
            "shrinking canonical horizon");
    const PhysicsSandboxStateView restoredShrunk = Require(
            resized.RestoreState(snapshot),
            "restoring snapshot after shrinking horizon");
    if (restoredShrunk.timeMs != 2000u) {
        std::cerr << "shrunk-horizon snapshot restored at wrong time\n";
        return false;
    }
    const PhysicsSandboxStateView shrunk = Require(
            resized.AdvanceTicks(200u),
            "advancing shrunk canonical horizon");
    PhysicsSandbox freshShrunk = create(4000u);
    const PhysicsSandboxStateView expectedShrunk = Require(
            freshShrunk.AdvanceTicks(400u),
            "advancing fresh shrunk horizon");
    if (!SameSandboxState(shrunk, expectedShrunk)) {
        std::cerr << "shrunk cached simulation diverged from a fresh run\n";
        return false;
    }
    return true;
}

bool CheckFinishExport(const char *packsDirectory, const char *replayPath) {
    const auto base = forevertas::ExtractReplayInputScript(packsDirectory, replayPath);
    const auto parsed = forevertas::ParseInputScript(base + "\n100.00 rel up");
    if (!parsed) throw std::runtime_error(*parsed.error);
    forevertas::SearchRequest request{packsDirectory, replayPath};
    request.backend = forevertas::PhysicsBackend::OptimizedCpu;
    request.simulationHorizonMs = 60000;
    request.baseInputCommands = parsed.commands;
    request.evaluationTarget = {forevertas::kPreciseFinishTimeEvaluationId, {}};
    forevertas::SearchRunControl control;
    control.iterationLimit = 0;
    control.sampleBestTimeline = false;
    const auto result = forevertas::RunSearch(request, &control);
    if (!result.bestState.raceCompleted) {
        std::cerr << "finish export fixture did not complete\n";
        return false;
    }
    const auto trimmed = forevertas::FormatResultInputScript(
            result.bestInputs, request.evaluationTarget.id, result.bestState);
    if (trimmed.find("100.00") != std::string::npos ||
        request.baseInputCommands.size() != parsed.commands.size()) return false;
    const auto trimmedCommands = forevertas::ParseInputScript(trimmed);
    if (!trimmedCommands) throw std::runtime_error(*trimmedCommands.error);
    request.baseInputCommands = trimmedCommands.commands;
    const auto replayed = forevertas::RunSearch(request, &control);
    if (result.bestState.finishTime != replayed.bestState.finishTime ||
        result.bestEvaluationTimeMs != replayed.bestEvaluationTimeMs) {
        std::cerr << "trimmed exported inputs changed the achieved finish\n";
        return false;
    }
    return true;
}

bool CheckInputAfterHorizonAccepted(const char *packsDirectory,
                                    const char *replayPath) {
    forevertas::SearchRequest request{packsDirectory, replayPath};
    request.backend = forevertas::PhysicsBackend::OptimizedCpu;
    forevertas::ParsedInputCommand lateInput;
    lateInput.userTimeMs = 100000;
    lateInput.action = forevertas::SandboxInputAction::Steer;
    lateInput.value.kind = PhysicsSandboxInputValueKind::Analog;
    lateInput.value.analog = 12345;
    lateInput.sourceLine = 300u;
    request.baseInputCommands = {lateInput};

    forevertas::SearchRunControl control;
    control.iterationLimit = 0u;
    control.sampleBestTimeline = false;
    static_cast<void>(forevertas::RunSearch(request, &control));
    return true;
}

bool CheckScriptedTargetIntegration(const char *packsDirectory,
                                    const char *replayPath) {
    forevertas::SearchRequest request{packsDirectory, replayPath};
    request.backend = forevertas::PhysicsBackend::OptimizedCpu;
    request.evaluationTarget = {
            forevertas::kScriptedTargetEvaluationId,
            {{"minTimeMs", "1000"}, {"maxTimeMs", "1010"},
             {"script", "# objectives\nmax car.speed\nmin car.y"}}};
    forevertas::SearchRunControl control;
    control.iterationLimit = 2u;
    control.sampleBestTimeline = false;
    const forevertas::SearchResult result =
            forevertas::RunSearch(request, &control);
    if (result.iterations != 2u ||
        result.objectiveScores.size() != 2u ||
        result.metricValues.size() != 2u ||
        !std::isfinite(result.metricValues[0]) ||
        !std::isfinite(result.metricValues[1])) {
        std::cerr << "scripted target did not retain structured metrics\n";
        return false;
    }
    request.backend = forevertas::PhysicsBackend::MultiThreadedCpu;
    request.parallelSampleCount = 2u;
    const forevertas::SearchResult parallel =
            forevertas::RunSearch(request, &control);
    if (parallel.iterations != result.iterations ||
        parallel.winningIterationIndex !=
                result.winningIterationIndex ||
        parallel.objectiveScores != result.objectiveScores ||
        parallel.metricValues != result.metricValues ||
        parallel.bestInputs.size() != result.bestInputs.size()) {
        std::cerr << "multi-worker custom target lost ordered Pareto parity\n";
        return false;
    }
    request.backend = forevertas::PhysicsBackend::OptimizedCpu;
    request.evaluationTarget.settings = {
            {"minTimeMs", "0"}, {"maxTimeMs", "20"},
            {"script", "max car.speed"}};
    const forevertas::SearchResult prefix =
            forevertas::RunSearch(request, &control);
    if (prefix.iterations != 2u ||
        prefix.bestEvaluationTimeMs != 20.0 ||
        prefix.winnerSource != forevertas::SearchWinnerSource::Baseline) {
        std::cerr << "scripted target lost the shared prefix before mutation\n";
        return false;
    }
    return true;
}

bool CheckCanonicalHorizonAndLateInputs(const char *packsDirectory,
                                        const char *replayPath) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    const ReplayIdentity identity{replayPath};
    const AssetBytes replay = Require(
            forevertas::ReadReplayFileUtf8(replayPath, identity),
            "reading canonical horizon replay");

    PhysicsSandboxOptions recordedOptions;
    recordedOptions.backend = SimulationBackend::Reference;
    recordedOptions.tickDurationMs = forevertas::kSearchTickDurationMs;
    PhysicsSandbox recorded = Require(
            CreatePhysicsSandbox(
                    Require(OpenInstalledPackDirectory(packsDirectory),
                            "opening recorded horizon Packs"),
                    recordedOptions),
            "creating recorded horizon sandbox");
    const PhysicsSandboxStateView recordedInitial = Require(
            recorded.LoadReplay({replay.data(), replay.size()}, identity),
            "loading recorded horizon replay");
    const std::uint32_t horizon = static_cast<std::uint32_t>(
            ((recordedInitial.durationMs + 1009u) / 10u) * 10u);

    PhysicsSandboxOptions canonicalOptions;
    canonicalOptions.backend = SimulationBackend::Reference;
    canonicalOptions.tickDurationMs = forevertas::kSearchTickDurationMs;
    canonicalOptions.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    canonicalOptions.simulationHorizonMs = horizon;
    PhysicsSandbox canonical = Require(
            CreatePhysicsSandbox(
                    Require(OpenInstalledPackDirectory(packsDirectory),
                            "opening canonical horizon Packs"),
                    canonicalOptions),
            "creating canonical horizon sandbox");
    const PhysicsSandboxStateView canonicalInitial = Require(
            canonical.LoadReplay({replay.data(), replay.size()}, identity),
            "loading canonical horizon replay");
    const std::vector<PhysicsSandboxInputEvent> fixed = Require(
            canonical.ReadInputs(), "reading canonical fixed inputs");
    if (canonicalInitial.durationMs != horizon || fixed.size() != 1u ||
        fixed.front().timeMs != 0 ||
        fixed.front().action != PhysicsSandboxInputAction::RaceRunning) {
        std::cerr << "canonical sandbox retained recorded timeline data\n";
        return false;
    }

    forevertas::ParsedInputCommand inside;
    inside.userTimeMs = recordedInitial.durationMs + 100;
    inside.action = forevertas::SandboxInputAction::Steer;
    inside.value.kind = PhysicsSandboxInputValueKind::Analog;
    inside.value.analog = 12345;
    inside.sourceLine = 1u;
    forevertas::ParsedInputCommand late = inside;
    late.userTimeMs = horizon + 100;
    late.value.analog = -12345;
    late.sourceLine = 2u;
    const forevertas::InputScriptBaselineResult baseline =
            forevertas::BuildInputScriptBaseline(
                    fixed,
                    {inside, late},
                    forevertas::kSearchTickDurationMs);
    if (!baseline) throw std::runtime_error(*baseline.error);
    Require(canonical.ReplaceInputs(baseline.events),
            "applying canonical late inputs");
    const std::vector<PhysicsSandboxInputEvent> stored = Require(
            canonical.ReadInputs(), "reading stored canonical late inputs");
    if (stored.size() != 3u ||
        stored.back().timeMs <= static_cast<std::int64_t>(horizon)) {
        std::cerr << "late canonical input was not preserved\n";
        return false;
    }
    const PhysicsSandboxStateView finalState = Require(
            canonical.AdvanceTicks(
                    horizon / forevertas::kSearchTickDurationMs),
            "advancing canonical horizon");
    return finalState.timeMs == horizon &&
            finalState.steering ==
                    static_cast<float>(inside.value.analog) /
                            forevervalidator::kAnalogInputScale;
}

PhysicsSandboxStateView RunCanonicalFixture(
        const char *packsDirectory,
        const std::filesystem::path &replayPath,
        forevervalidator::SimulationBackend backend) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    const ReplayIdentity identity{replayPath.string()};
    const AssetBytes replay = Require(
            forevertas::ReadReplayFileUtf8(replayPath.string(), identity),
            "reading paired canonical fixture");
    PhysicsSandboxOptions options;
    options.backend = backend;
    options.tickDurationMs = forevertas::kSearchTickDurationMs;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs =
            forevertas::kDefaultSimulationHorizonMs;
    PhysicsSandbox sandbox = Require(
            CreatePhysicsSandbox(
                    Require(OpenInstalledPackDirectory(packsDirectory),
                            "opening paired fixture Packs"),
                    options),
            "creating paired canonical sandbox");
    Require(sandbox.LoadScenario({replay.data(), replay.size()}, identity),
            "loading paired canonical scenario fixture");
    std::vector<PhysicsSandboxInputEvent> inputs = Require(
            sandbox.ReadInputs(), "reading paired canonical inputs");
    inputs.push_back({10,
                      PhysicsSandboxInputAction::Accelerate,
                      {PhysicsSandboxInputValueKind::Switch,
                       PhysicsSandboxSwitchState::Pressed,
                       0}});
    inputs.push_back({10,
                      PhysicsSandboxInputAction::Steer,
                      {PhysicsSandboxInputValueKind::Analog,
                       PhysicsSandboxSwitchState::Released,
                       8192}});
    Require(sandbox.ReplaceInputs(std::move(inputs)),
            "applying paired canonical inputs");
    return Require(
            sandbox.AdvanceTicks(
                    forevertas::kDefaultSimulationHorizonMs /
                    forevertas::kSearchTickDurationMs),
            "advancing paired canonical fixture");
}

bool SameCanonicalResult(const PhysicsSandboxStateView &left,
                         const PhysicsSandboxStateView &right) {
    return left.timeMs == right.timeMs &&
            left.car.position.x == right.car.position.x &&
            left.car.position.y == right.car.position.y &&
            left.car.position.z == right.car.position.z &&
            left.car.rotationX == right.car.rotationX &&
            left.car.rotationY == right.car.rotationY &&
            left.car.rotationZ == right.car.rotationZ &&
            left.car.rotationW == right.car.rotationW &&
            left.car.linearSpeed.x == right.car.linearSpeed.x &&
            left.car.linearSpeed.y == right.car.linearSpeed.y &&
            left.car.linearSpeed.z == right.car.linearSpeed.z &&
            left.steering == right.steering &&
            left.accelerate == right.accelerate &&
            left.brake == right.brake &&
            left.checkpointsCollected == right.checkpointsCollected &&
            left.raceCompleted == right.raceCompleted &&
            left.finishTimeMs == right.finishTimeMs;
}

bool CheckPairedCanonicalFixtures(const char *packsDirectory,
                                  const char *replayPath) {
    const std::filesystem::path fixturesRoot =
            std::filesystem::path(replayPath).parent_path().parent_path();
    const std::filesystem::path first =
            fixturesRoot /
            "tmuf_exchange_1000_per_pair/Speed/DesertCar/"
            "7220162.Replay.Gbx";
    const std::filesystem::path second =
            fixturesRoot /
            "tmuf_exchange_4900/Speed/DesertCar/6966118.Replay.Gbx";
    if (!std::filesystem::is_regular_file(first) ||
        !std::filesystem::is_regular_file(second)) {
        return true;
    }
    const std::vector<forevervalidator::SimulationBackend> backends{
            forevervalidator::SimulationBackend::Reference,
            forevervalidator::SimulationBackend::OptimizedCpu,
#if FOREVERVALIDATOR_HAS_CUDA
            forevervalidator::SimulationBackend::Cuda,
#endif
    };
    for (const forevervalidator::SimulationBackend backend : backends) {
        if (!SameCanonicalResult(
                    RunCanonicalFixture(packsDirectory, first, backend),
                    RunCanonicalFixture(packsDirectory, second, backend))) {
            std::cerr << "paired canonical fixtures depended on recorded "
                         "controls, markers, or duration\n";
            return false;
        }
    }
    return true;
}

bool CheckStandaloneChallengeFixture(
        const char *packsDirectory,
        const char *pairedReplayPath,
        const char *challengePath) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    const auto loadRecorded = [&](const char *path) {
        const ReplayIdentity identity{path};
        const AssetBytes bytes = Require(
                forevertas::ReadReplayFileUtf8(path, identity),
                "reading recorded scenario fixture");
        PhysicsSandboxOptions options;
        options.backend = SimulationBackend::Reference;
        options.tickDurationMs = forevertas::kSearchTickDurationMs;
        options.timelineMode = PhysicsSandboxTimelineMode::RecordedReplay;
        PhysicsSandbox sandbox = Require(
                CreatePhysicsSandbox(
                        Require(OpenInstalledPackDirectory(packsDirectory),
                                "opening recorded scenario Packs"),
                        options),
                "creating recorded scenario sandbox");
        return sandbox.LoadScenario(
                {bytes.data(), bytes.size()}, identity);
    };
    if (!loadRecorded(pairedReplayPath) || loadRecorded(challengePath)) {
        std::cerr << "standalone challenge entered recorded replay mode\n";
        return false;
    }
    const std::vector<forevervalidator::SimulationBackend> backends{
            forevervalidator::SimulationBackend::Reference,
            forevervalidator::SimulationBackend::OptimizedCpu,
#if FOREVERVALIDATOR_HAS_CUDA
            forevervalidator::SimulationBackend::Cuda,
#endif
    };
    for (const forevervalidator::SimulationBackend backend : backends) {
        if (!SameCanonicalResult(
                    RunCanonicalFixture(
                            packsDirectory, pairedReplayPath, backend),
                    RunCanonicalFixture(
                            packsDirectory, challengePath, backend))) {
            std::cerr << "standalone challenge did not match its paired "
                         "replay in canonical mode\n";
            return false;
        }
    }
    return true;
}

}  // namespace

// Accumulates the observed trajectory, so a branch that inherited the wrong
// physics state, inputs, or session would report a different score.
class TrajectorySession final
    : public forevertas::IterationEvaluationSession {
public:
    std::unique_ptr<forevertas::IterationEvaluationSession> Clone()
            const override {
        return std::make_unique<TrajectorySession>(*this);
    }

    std::optional<forevertas::EvaluationSample> Observe(
            const std::optional<PhysicsSandboxStateView> &,
            const PhysicsSandboxStateView &current) override {
        sum_ += 3.0 * static_cast<double>(current.car.position.x) +
                static_cast<double>(current.car.position.z) +
                static_cast<double>(current.steering);
        return forevertas::EvaluationSample{
                sum_, static_cast<double>(current.timeMs), "trajectory"};
    }

private:
    double sum_ = 0.0;
};

class TrajectoryEvaluator final : public forevertas::IterationEvaluator {
public:
    forevertas::EvaluationPlan Plan(
            std::int64_t simulationHorizonMs,
            std::int64_t earliestMutationTimeMs,
            std::uint32_t) const override {
        return {earliestMutationTimeMs, simulationHorizonMs};
    }

    std::unique_ptr<forevertas::IterationEvaluationSession>
    CreateSession() const override {
        return std::make_unique<TrajectorySession>();
    }

    bool IsBetter(const forevertas::EvaluationSample &iteration,
                  const forevertas::EvaluationSample &incumbent)
            const override {
        return iteration.score > incumbent.score;
    }

    bool CompareAtEndOnly() const override { return true; }
};

PhysicsSandbox CreateReplayInputSandbox(const char *packsDirectory,
                                        const char *replayPath) {
    const forevervalidator::ReplayIdentity identity{replayPath};
    const forevervalidator::AssetBytes replay = Require(
            forevertas::ReadReplayFileUtf8(replayPath, identity),
            "reading tree-search replay");
    forevervalidator::experimental::PhysicsSandboxOptions options;
    options.backend = forevertas::ToForeverValidatorBackend(
            forevertas::PhysicsBackend::OptimizedCpu);
    options.tickDurationMs = forevertas::kSearchTickDurationMs;
    options.timelineMode = forevervalidator::experimental::
            PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = forevertas::kDefaultSimulationHorizonMs;
    PhysicsSandbox sandbox = Require(
            forevervalidator::experimental::CreatePhysicsSandbox(
                    Require(forevervalidator::OpenInstalledPackDirectory(
                                    packsDirectory),
                            "opening tree-search Packs"),
                    options),
            "creating tree-search sandbox");
    Require(sandbox.LoadScenario({replay.data(), replay.size()}, identity),
            "loading tree-search scenario");
    const forevertas::InputScriptParseResult parsed =
            forevertas::ParseInputScript(
                    forevertas::ExtractReplayInputScript(
                            packsDirectory, replayPath));
    if (!parsed) throw std::runtime_error(*parsed.error);
    forevertas::InputScriptBaselineResult baseline =
            forevertas::BuildInputScriptBaseline(
                    Require(sandbox.ReadInputs(), "reading tree inputs"),
                    parsed.commands,
                    forevertas::kSearchTickDurationMs);
    if (!baseline) throw std::runtime_error(*baseline.error);
    forevertas::ConvertKeyboardSteeringToAnalog(baseline.events);
    Require(sandbox.ReplaceInputs(std::move(baseline.events)),
            "applying tree-search replay inputs");
    return sandbox;
}

// Replays one attempt from tick zero exactly as a flat iteration observes it.
double IndependentTrajectoryScore(
        PhysicsSandbox &sandbox,
        const forevervalidator::experimental::PhysicsSandboxState &start,
        const std::vector<PhysicsSandboxInputEvent> &inputs,
        std::int64_t evaluationStartMs) {
    Require(sandbox.RestoreState(start), "restoring independent replay");
    Require(sandbox.ReplaceInputs(inputs), "applying independent inputs");
    PhysicsSandboxStateView state =
            Require(sandbox.ReadState(), "reading independent state");
    while (static_cast<std::int64_t>(state.timeMs) + 10 < evaluationStartMs) {
        state = Require(sandbox.AdvanceTicks(1u), "advancing independent");
    }
    TrajectorySession session;
    double score = 0.0;
    while (state.timeMs <
           forevertas::kDefaultSimulationHorizonMs) {
        const PhysicsSandboxStateView previous = state;
        state = Require(sandbox.AdvanceTicks(1u), "observing independent");
        score = session.Observe(previous, state)->score;
        if (state.raceCompleted) break;
    }
    return score;
}

// A quarter (0 to 3) of the shapes: every attempt of every search is replayed.
bool CheckTreeSearchMatchesIndependentReplays(const char *packsDirectory,
                                              const char *replayPath,
                                              std::size_t quarter) {
    std::vector<std::unique_ptr<forevertas::InputMutator>> passes;
    for (const auto &registration : forevertas::ModifierRegistry()) {
        passes.push_back(registration.create(
                registration.defaultSettings,
                forevertas::kSearchTickDurationMs));
    }
    const forevertas::CompositeInputMutator mutator(std::move(passes));
    const TrajectoryEvaluator evaluator;
    PhysicsSandbox verifier =
            CreateReplayInputSandbox(packsDirectory, replayPath);
    const auto start = Require(verifier.CaptureState(),
                               "capturing independent start");

    // The later shapes decouple leaves from segments and branch a random
    // subset of the active segments; the others apply a single shared draw
    // or keep the tree's base inputs.
    const std::vector<forevertas::TreeSearchSettings> shapes{
            {4u, 0u, 0u, false, false, 0u, false},
            {6u, 12u, 2u, false, false, 0u, false},
            {6u, 12u, 1u, false, true, 0u, false},
            {6u, 8u, 0u, true, true, 0u, false},
            // Geometric sizes, escalation, thinning with bandit choice, and
            // late choice.
            {8u, 0u, 0u, true, true, 0u, false, true},
            {8u, 0u, 0u, false, true, 0u, false, false, 2u},
            {6u, 0u, 1u, false, true, 0u, false, false, 0u, 50u,
             forevertas::TreeSegmentChoice::Bandit},
            {6u, 0u, 1u, false, true, 0u, false, false, 0u, 100u,
             forevertas::TreeSegmentChoice::Late}};
    for (std::size_t shape = quarter; shape < shapes.size(); shape += 4u)
    for (const bool autoPromoteBest : {false, true}) {
        PhysicsSandbox sandbox =
                CreateReplayInputSandbox(packsDirectory, replayPath);
        forevertas::TreeSearchSettings settings = shapes[shape];
        settings.autoPromoteBest = autoPromoteBest;
        std::vector<std::pair<std::uint64_t, forevertas::SearchLiveUpdate>>
                attempts;
        bool missingAttempt = false;
        forevertas::SearchRunControl control;
        control.iterationLimit = 48u;
        control.sampleBestTimeline = false;
        control.attemptCompleted =
                [&](std::optional<std::uint64_t> index,
                    std::optional<forevertas::SearchLiveUpdate> attempt) {
                    if (!index) return;
                    if (!attempt) {
                        missingAttempt = true;
                        return;
                    }
                    attempts.emplace_back(*index, std::move(*attempt));
                };
        const forevertas::SearchResult result =
                forevertas::TreeSearch(settings)
                        .Run({sandbox,
                              forevertas::kSearchTickDurationMs,
                              mutator,
                              evaluator,
                              &control});
        bool dense = attempts.size() == result.iterations;
        for (std::size_t index = 0u; index < attempts.size(); ++index) {
            dense &= attempts[index].first == index;
        }
        if (result.iterations != 48u || missingAttempt || !dense) {
            std::cerr << "tree search did not report one ordered attempt per "
                         "leaf: iterations="
                      << result.iterations << " attempts=" << attempts.size()
                      << '\n';
            return false;
        }
        std::size_t distinctInputs = 0u;
        for (std::size_t index = 0u; index < attempts.size(); ++index) {
            const forevertas::SearchLiveUpdate &attempt =
                    attempts[index].second;
            const double independent = IndependentTrajectoryScore(
                    verifier, start, attempt.bestInputs,
                    mutator.EarliestMutationTimeMs());
            if (independent != attempt.bestScore) {
                std::cerr << "tree attempt " << attempts[index].first
                          << " scored " << attempt.bestScore
                          << " but an independent replay scored "
                          << independent << '\n';
                return false;
            }
            const bool repeated = std::any_of(
                    attempts.begin(),
                    attempts.begin() + static_cast<std::ptrdiff_t>(index),
                    [&](const auto &earlier) {
                        return forevertas::FormatInputScript(
                                       earlier.second.bestInputs) ==
                                forevertas::FormatInputScript(
                                        attempt.bestInputs);
                    });
            distinctInputs += repeated ? 0u : 1u;
        }
        // Siblings never repeat a draw; only separate trees could.
        if (distinctInputs + 2u < attempts.size()) {
            std::cerr << "tree search repeated attempts: " << distinctInputs
                      << " distinct of " << attempts.size() << '\n';
            return false;
        }
        const double bestIndependent = IndependentTrajectoryScore(
                verifier, start, result.bestInputs,
                mutator.EarliestMutationTimeMs());
        if (bestIndependent != result.bestScore) {
            std::cerr << "tree search best scored " << result.bestScore
                      << " but its inputs replay to " << bestIndependent
                      << '\n';
            return false;
        }
    }
    return true;
}

bool CheckTreeSearchBackends(const char *packsDirectory,
                             const char *replayPath) {
    const forevertas::InputScriptParseResult parsed =
            forevertas::ParseInputScript(
                    forevertas::ExtractReplayInputScript(
                            packsDirectory, replayPath));
    if (!parsed) throw std::runtime_error(*parsed.error);
    forevertas::SearchRequest request{packsDirectory, replayPath};
    request.backend = forevertas::PhysicsBackend::MultiThreadedCpu;
    request.parallelSampleCount = 3u;
    request.baseInputCommands = parsed.commands;
    request.searchAlgorithm = {forevertas::kTreeSearchId,
                               forevertas::DefaultTreeSearchOptionSettings()};
    request.searchAlgorithm.settings["segmentCount"] = "5";
    forevertas::SearchRunControl control;
    control.iterationLimit = 30u;
    control.sampleBestTimeline = false;
    std::uint64_t reported = 0u;
    control.statisticsChanged =
            [&](const forevertas::SearchStatisticsUpdate &statistics) {
                reported = std::max(reported, statistics.iterations);
            };
    const forevertas::SearchResult parallel =
            forevertas::RunSearch(request, &control);
    if (parallel.iterations != 30u || reported > 30u ||
        parallel.bestInputs.empty()) {
        std::cerr << "multi-threaded tree search did not run 30 leaves: "
                  << parallel.iterations << '\n';
        return false;
    }
    request.searchAlgorithm.settings["autoPromoteBest"] = "true";
    const forevertas::SearchResult promoted =
            forevertas::RunSearch(request, &control);
    if (promoted.iterations != 30u) {
        std::cerr << "promoting multi-threaded tree search did not run 30 "
                     "leaves\n";
        return false;
    }
    // A portfolio runs one worker as basic bruteforce on the shared best.
    request.searchAlgorithm.settings["flatWorkerCount"] = "1";
    const forevertas::SearchResult portfolio =
            forevertas::RunSearch(request, &control);
    if (portfolio.iterations != 30u || portfolio.bestInputs.empty()) {
        std::cerr << "tree search portfolio did not run 30 attempts: "
                  << portfolio.iterations << '\n';
        return false;
    }
    // Adaptive escalation runs the same engine as its own search option,
    // with islands that migrate immediately and after a pause.
    for (const char *migration : {"0", "1"}) {
        forevertas::SearchRequest escalation = request;
        escalation.searchAlgorithm = {
                forevertas::kAdaptiveEscalationSearchId,
                forevertas::DefaultAdaptiveEscalationOptionSettings()};
        escalation.searchAlgorithm.settings["escalateAfterTrees"] = "2";
        escalation.searchAlgorithm.settings["autoPromoteBest"] = "true";
        escalation.searchAlgorithm.settings["migrationSeconds"] = migration;
        const forevertas::SearchResult escalated =
                forevertas::RunSearch(escalation, &control);
        if (escalated.iterations != 30u || escalated.bestInputs.empty()) {
            std::cerr << "adaptive escalation did not run 30 attempts: "
                      << escalated.iterations << '\n';
            return false;
        }
    }
#if FOREVERVALIDATOR_HAS_CUDA
    request.backend = forevertas::PhysicsBackend::Cuda;
    request.parallelSampleCount = 64u;
    if (forevertas::RunSearch(request, &control).iterations != 30u) {
        std::cerr << "CUDA tree search did not run 30 attempts\n";
        return false;
    }
#endif
    return true;
}

bool CheckGpuSegmentSearch(const char *packs, const char *replay,
        forevertas::PhysicsBackend backend) {
#if FOREVERVALIDATOR_HAS_CUDA || FOREVERVALIDATOR_HAS_HIP
    forevertas::SearchRequest request{packs, replay};
    request.backend = backend;
    request.parallelSampleCount = 2u;
    request.simulationHorizonMs = 1000u;
    const auto parsed = forevertas::ParseInputScript(
            forevertas::ExtractReplayInputScript(packs, replay));
    if (!parsed) throw std::runtime_error(*parsed.error);
    request.baseInputCommands = parsed.commands;
    const auto *modifier = forevertas::FindModifier(forevertas::kRandomSteeringModifierId);
    request.modifiers = {{modifier->id, modifier->defaultSettings}};
    request.modifiers.front().settings["minTimeMs"] = "0";
    request.modifiers.front().settings["maxTimeMs"] = "990";
    request.evaluationTarget.settings["minTimeMs"] = "1000";
    request.evaluationTarget.settings["maxTimeMs"] = "1000";
    forevertas::SearchRunControl control;
    control.iterationLimit = 8u;
    control.sampleBestTimeline = false;
    control.sampleImprovementTimelines = false;
    for (const char *id : {forevertas::kTreeSearchId,
                          forevertas::kAdaptiveEscalationSearchId}) {
        const auto *algorithm = forevertas::FindSearchAlgorithm(id);
        request.searchAlgorithm = {algorithm->id, algorithm->defaultSettings};
        request.searchAlgorithm.settings["segmentCount"] = "4";
        if (algorithm->id == forevertas::kAdaptiveEscalationSearchId) {
            request.searchAlgorithm.settings["escalateAfterTrees"] = "1";
        }
        const auto result = forevertas::RunSearch(request, &control);
        if (result.iterations != 8u || !std::isfinite(result.bestScore)) {
            std::cerr << "GPU segment search failed: " << id << '\n';
            return false;
        }
    }
    control.iterationLimit = 2u;
    request.searchAlgorithm = {forevertas::kTreeSearchId,
            forevertas::FindSearchAlgorithm(forevertas::kTreeSearchId)->defaultSettings};
    request.searchAlgorithm.settings["segmentCount"] = "4";
    for (const char *id : {forevertas::kExistingEventPerturbationModifierId,
                          forevertas::kSmoothSteeringModifierId,
                          forevertas::kInputInsertionModifierId,
                          forevertas::kInputDeletionModifierId}) {
        const auto *registration = forevertas::FindModifier(id);
        request.modifiers = {{registration->id, registration->defaultSettings}};
        auto &settings = request.modifiers.front().settings;
        settings["minTimeMs"] = "0";
        settings["maxTimeMs"] = "790";
        if (registration->id == forevertas::kExistingEventPerturbationModifierId) {
            settings["maxTimeShiftMs"] = "100";
        }
        if (registration->id == forevertas::kInputInsertionModifierId) {
            settings["steerMaxHoldMs"] = "300";
            settings["accelerateMaxHoldMs"] = "300";
            settings["brakeMaxHoldMs"] = "300";
        }
        const auto result = forevertas::RunSearch(request, &control);
        if (result.iterations != 2u || !std::isfinite(result.bestScore)) {
            std::cerr << "GPU segment modifier search failed: " << id << '\n';
            return false;
        }
    }
    std::cout << "PASS GPU tree/adaptive and all five segmented modifiers (24 candidates total)\n";
    return true;
#else
    static_cast<void>(packs);
    static_cast<void>(replay);
    static_cast<void>(backend);
    throw std::runtime_error("GPU segment smoke requires CUDA or HIP");
#endif
}

int main(int argc, char **argv) {
    // A last argument part=N/M: every M-th check from the N-th, so that a test takes at most a minute.
    std::size_t part = 0u, parts = 1u;
    if (const std::string last = argv[argc - 1]; argc > 3 && last.rfind("part=", 0) == 0) {
        const std::size_t slash = last.find('/');
        part = std::stoul(last.substr(5)) - 1u;
        parts = slash == std::string::npos ? 0u : std::stoul(last.substr(slash + 1u));
        if (part >= parts) return 2;
        --argc;
    }
    const bool gpuSegmentsOnly = argc == 4 && std::string_view(argv[1]) == "--gpu-segments-only";
    const bool hipSegmentsOnly = argc == 4 && std::string_view(argv[1]) == "--hip-segments-smoke";
    const bool finishExportOnly = argc == 4 && std::string_view(argv[1]) == "--finish-export-only";
    const bool multiThreadedOnly = argc == 4 && std::string_view(argv[1]) == "--multi-threaded-cpu-only";
    const bool mixedInputWindowOnly = argc == 4 && std::string_view(argv[1]) == "--mixed-input-window-only";
    const bool scriptedTargetOnly = argc == 4 && std::string_view(argv[1]) == "--scripted-target-only";
    const bool inputAfterHorizonOnly =
            argc == 4 &&
            std::string_view(argv[1]) == "--input-after-horizon-only";
    if ((!inputAfterHorizonOnly && !finishExportOnly && !multiThreadedOnly && !mixedInputWindowOnly && !scriptedTargetOnly && !gpuSegmentsOnly && !hipSegmentsOnly && argc != 3 && argc != 5) ||
        (inputAfterHorizonOnly && argc != 4)) {
        std::cerr << "expected Packs directory, replay path, and optional "
                     "paired replay/challenge paths\n";
        return 2;
    }

    try {
        if (gpuSegmentsOnly) {
#if FOREVERVALIDATOR_HAS_CUDA
            return CheckGpuSegmentSearch(argv[2], argv[3],
                    forevertas::PhysicsBackend::Cuda) ? 0 : 1;
#else
            throw std::runtime_error("CUDA segment smoke requires CUDA");
#endif
        }
        if (hipSegmentsOnly) {
#if FOREVERVALIDATOR_HAS_HIP
            return CheckGpuSegmentSearch(argv[2], argv[3],
                    forevertas::PhysicsBackend::Hip) ? 0 : 1;
#else
            throw std::runtime_error("HIP segment smoke requires HIP");
#endif
        }
        if (finishExportOnly) return CheckFinishExport(argv[2], argv[3]) ? 0 : 1;
        if (multiThreadedOnly) return CheckMultiThreadedCpuBackend(argv[2], argv[3]) ? 0 : 1;
        if (mixedInputWindowOnly) return CheckMixedInputWindowParity(argv[2], argv[3]) ? 0 : 1;
        if (scriptedTargetOnly) return CheckScriptedTargetIntegration(argv[2], argv[3]) ? 0 : 1;
        if (inputAfterHorizonOnly) {
            return CheckInputAfterHorizonAccepted(argv[2], argv[3])
                    ? 0
                    : 1;
        }
        const char *const packs = argv[1], *const replay = argv[2];
        const std::function<bool()> checks[] = {
            [&] { return CheckAutoPromoteSemantics(packs, replay); },
            [&] { return CheckScriptedTargetIntegration(packs, replay); },
            [&] { return CheckEquivalentResultPrefersFewerInputs(packs, replay); },
            [&] { return CheckModifierWindowClampedToHorizon(packs, replay); },
            [&] { return CheckStatisticsWithoutEligibleBest(packs, replay); },
            [&] { return CheckCanonicalHorizonAndLateInputs(packs, replay); },
            [&] { return CheckPairedCanonicalFixtures(packs, replay); },
            [&] { return argc != 5 || CheckStandaloneChallengeFixture(packs, argv[3], argv[4]); },
#if FOREVERVALIDATOR_HAS_CUDA
            [&] { return CheckCudaAutoPromoteAcrossBatches(packs, replay); },
#endif
            [&] { return CheckCachedScriptIsolation(packs, replay); },
            [&] { return CheckCachedHorizonIsolation(packs, replay); },
            [&] { return CheckKeyboardSteeringBaseline(packs, replay); },
            [&] { return CheckKeyboardSteeringPhysicsParity(packs, replay); },
            [&] { return CheckSandboxCloneAndWindowParity(packs, replay); },
            [&] { return CheckMixedInputWindowParity(packs, replay); },
            [&] { return CheckResizableCanonicalHorizon(packs, replay); },
            [&] { return CheckMultiThreadedCpuBackend(packs, replay); },
            [&] { return CheckTreeSearchMatchesIndependentReplays(packs, replay, 0u); },
            [&] { return CheckTreeSearchMatchesIndependentReplays(packs, replay, 1u); },
            [&] { return CheckTreeSearchMatchesIndependentReplays(packs, replay, 2u); },
            [&] { return CheckTreeSearchMatchesIndependentReplays(packs, replay, 3u); },
            [&] { return CheckTreeSearchBackends(packs, replay); },
            [&] { return CheckStuntTargetBackend(packs, replay, forevertas::PhysicsBackend::Reference); },
            [&] { return CheckStuntTargetBackend(packs, replay, forevertas::PhysicsBackend::OptimizedCpu); },
            [&] { return RunBackend(packs, replay, forevertas::PhysicsBackend::Reference); },
            [&] { return RunBackend(packs, replay, forevertas::PhysicsBackend::OptimizedCpu); },
#if FOREVERVALIDATOR_HAS_CUDA
            [&] { return CheckStuntTargetBackend(packs, replay, forevertas::PhysicsBackend::Cuda); },
            [&] { return RunBackend(packs, replay, forevertas::PhysicsBackend::Cuda); },
#endif
#if FOREVERVALIDATOR_HAS_HIP
            [&] { return CheckStuntTargetBackend(packs, replay, forevertas::PhysicsBackend::Hip); },
            [&] { return RunBackend(packs, replay, forevertas::PhysicsBackend::Hip); },
#endif
        };
        for (std::size_t index = part; index < std::size(checks); index += parts) {
            const auto start = std::chrono::steady_clock::now();
            if (!checks[index]()) return 1;
            std::cout << "check " << index << ": "
                      << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << " s\n";
        }
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
