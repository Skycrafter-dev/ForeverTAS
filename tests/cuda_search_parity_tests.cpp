#include "conditions/condition_program.h"
#include "diagnostics/diagnostics_log.h"
#include "mutations/input_event_utils.h"
#include "mutations/input_event_formatter.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "replay_file_io.h"
#include "searches/algorithm_registry.h"
#include "searches/result_input_script.h"
#include "searches/search_runner.h"

#include <forevervalidator/experimental/physics_sandbox.h>
#include <forevervalidator/native.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <exception>
#include <fstream>
#include <future>
#include <iostream>
#include <iomanip>
#include <iterator>
#include <map>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(__linux__)
#include <pthread.h>
#endif

namespace {

using forevertas::OptionConfiguration;
using forevertas::SearchRequest;
using forevertas::SearchResult;

const std::vector<forevertas::ParsedInputCommand> &ReplayInputCommands(
        const char *packs,
        const char *replay) {
    static std::mutex mutex;
    static std::map<std::pair<std::string, std::string>,
                    std::vector<forevertas::ParsedInputCommand>> cache;
    const std::pair<std::string, std::string> key{packs, replay};
    std::scoped_lock lock(mutex);
    const auto existing = cache.find(key);
    if (existing != cache.end()) {
        return existing->second;
    }
    forevertas::InputScriptParseResult parsed =
            forevertas::ParseInputScript(
                    forevertas::ExtractReplayInputScript(packs, replay));
    if (!parsed) {
        throw std::runtime_error(*parsed.error);
    }
    return cache.emplace(key, std::move(parsed.commands)).first->second;
}

bool SameInputs(
        const std::vector<forevertas::SandboxInputEvent> &left,
        const std::vector<forevertas::SandboxInputEvent> &right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0u; index < left.size(); ++index) {
        if (!forevertas::SameInputEvent(left[index], right[index])) {
            return false;
        }
    }
    return true;
}

SearchResult Run(const char *packs,
                 const char *replay,
                 forevertas::PhysicsBackend backend,
                 std::uint32_t batchSize,
                 std::uint64_t iterations,
                 std::vector<OptionConfiguration> modifiers,
                 OptionConfiguration evaluator,
                 bool calibrate = false,
                 std::vector<std::uint32_t> *calibrationUpdates = nullptr,
                 bool sampleBestTimeline = false,
                 std::optional<std::int64_t>
                         evaluationEndTimeLimitMs = std::nullopt,
                 bool *calibrationCompleted = nullptr,
                 bool stopAfterCalibration = false,
                 bool autoPromoteBest = false,
                 std::uint32_t simulationHorizonMs =
                         forevertas::kDefaultSimulationHorizonMs,
                 const std::string &conditionScript = {},
                 std::uint64_t *winnerResolutionCount = nullptr,
                 const std::vector<forevertas::ParsedInputCommand>
                         *baseInputCommands = nullptr,
                 bool approximate = false) {
    SearchRequest request{packs, replay};
    request.approximatePhysics = approximate;
    request.baseInputCommands = baseInputCommands != nullptr
            ? *baseInputCommands
            : ReplayInputCommands(packs, replay);
    request.backend = backend;
    request.parallelSampleCount = batchSize;
    request.calibrateCudaParallelSampleCount = calibrate;
    request.simulationHorizonMs = simulationHorizonMs;
    request.searchAlgorithm.settings["autoPromoteBest"] =
            autoPromoteBest ? "true" : "false";
    request.modifiers = std::move(modifiers);
    request.evaluationTarget = std::move(evaluator);
    const forevertas::ConditionCompileResult condition =
            forevertas::CompileConditionScript(conditionScript);
    if (condition.error) {
        throw std::runtime_error(*condition.error);
    }
    request.condition = condition.program;
    forevertas::SearchRunControl control;
    control.iterationLimit = iterations;
    control.sampleBestTimeline = sampleBestTimeline;
    control.evaluationEndTimeLimitMs = evaluationEndTimeLimitMs;
    control.reuseLoadedSandbox = true;
    control.cudaBatchSizeChanged =
            [calibrationUpdates](std::uint32_t value) {
                if (calibrationUpdates != nullptr &&
                    (calibrationUpdates->empty() ||
                     calibrationUpdates->back() != value)) {
                    calibrationUpdates->push_back(value);
                }
            };
    control.cudaWinnerResolved = [winnerResolutionCount]() {
        if (winnerResolutionCount != nullptr) {
            ++*winnerResolutionCount;
        }
    };
    bool calibrationFinished = false;
    control.progressChanged =
            [calibrationCompleted, &calibrationFinished](
                    const forevertas::SearchProgress &progress) {
                if (progress.stage ==
                            forevertas::SearchProgressStage::
                                    Mutations) {
                    calibrationFinished = true;
                    if (calibrationCompleted != nullptr) {
                        *calibrationCompleted = true;
                    }
                }
            };
    control.stopRequested =
            [stopAfterCalibration, &calibrationFinished]() {
                return stopAfterCalibration &&
                        calibrationFinished;
            };
    return forevertas::RunSearch(request, &control);
}

bool SameAuthoritativeResult(const SearchResult &reference,
                             const SearchResult &cuda,
                             const std::string &label) {
    const bool same =
            reference.winnerSource == cuda.winnerSource &&
            reference.winningIterationIndex ==
                    cuda.winningIterationIndex &&
            reference.winningMutationCount ==
                    cuda.winningMutationCount &&
            reference.bestScore == cuda.bestScore &&
            reference.bestEvaluationTimeMs ==
                    cuda.bestEvaluationTimeMs &&
            reference.objectiveScores == cuda.objectiveScores &&
            reference.metricValues == cuda.metricValues &&
            reference.iterations == cuda.iterations &&
            (reference.mutationImprovementCount > 0u) ==
                    (cuda.mutationImprovementCount > 0u) &&
            SameInputs(reference.bestInputs, cuda.bestInputs);
    if (!same) {
        std::cerr << label
                  << " parity failed: reference winner="
                  << (reference.winningIterationIndex
                              ? std::to_string(
                                        *reference.winningIterationIndex)
                              : "baseline")
                  << " CUDA winner="
                  << (cuda.winningIterationIndex
                              ? std::to_string(
                                        *cuda.winningIterationIndex)
                              : "baseline")
                  << " reference score=" << reference.bestScore
                  << " CUDA score=" << cuda.bestScore
                  << " reference mutations="
                  << reference.totalMutationCount
                  << " CUDA mutations=" << cuda.totalMutationCount
                  << " sameWinner="
                  << (reference.winnerSource == cuda.winnerSource)
                  << " sameIteration="
                  << (reference.winningIterationIndex ==
                      cuda.winningIterationIndex)
                  << " sameMutationCount="
                  << (reference.winningMutationCount ==
                      cuda.winningMutationCount)
                  << " sameScore=" << (reference.bestScore == cuda.bestScore)
                  << " sameEvaluationTime="
                  << (reference.bestEvaluationTimeMs ==
                      cuda.bestEvaluationTimeMs)
                  << " sameIterations="
                  << (reference.iterations == cuda.iterations)
                  << " sameImprovementPresence="
                  << ((reference.mutationImprovementCount > 0u) ==
                      (cuda.mutationImprovementCount > 0u))
                  << "(" << reference.mutationImprovementCount
                  << "/" << cuda.mutationImprovementCount << ")"
                  << " sameInputs="
                  << SameInputs(reference.bestInputs, cuda.bestInputs)
                  << '\n';
    }
    return same;
}

OptionConfiguration DefaultModifier(const std::string &id) {
    const auto *registration = forevertas::FindModifier(id);
    if (registration == nullptr) {
        throw std::runtime_error("missing modifier registration: " + id);
    }
    return {registration->id, registration->defaultSettings};
}

OptionConfiguration DefaultEvaluator(const std::string &id) {
    const auto *registration =
            forevertas::FindEvaluationTarget(id);
    if (registration == nullptr) {
        throw std::runtime_error(
                "missing evaluator registration: " + id);
    }
    return {registration->id, registration->defaultSettings};
}

bool CheckParity(const char *packs,
                 const char *replay,
                 const std::string &label,
                 std::uint32_t batchSize,
                 std::uint64_t iterations,
                 const std::vector<OptionConfiguration> &modifiers,
                 const OptionConfiguration &evaluator,
                 bool requireMutationWinner = false,
                 double *cudaSeconds = nullptr,
                 std::optional<std::int64_t>
                         evaluationEndTimeLimitMs = std::nullopt,
                 const std::string &conditionScript = {},
                 std::uint32_t simulationHorizonMs =
                         forevertas::kDefaultSimulationHorizonMs) {
    const auto started = std::chrono::steady_clock::now();
    std::cout << "checking " << label << std::endl;
    std::future<SearchResult> reference = std::async(
            std::launch::async,
            [=]() {
                return Run(
                        packs,
                        replay,
                        forevertas::PhysicsBackend::Reference,
                        1u,
                        iterations,
                        modifiers,
                        evaluator,
                        false,
                        nullptr,
                        false,
                        evaluationEndTimeLimitMs,
                        nullptr,
                        false,
                        false,
                        simulationHorizonMs,
                        conditionScript);
            });
    const auto cudaStarted = std::chrono::steady_clock::now();
    const SearchResult cuda = Run(
            packs, replay, forevertas::PhysicsBackend::Cuda,
            batchSize, iterations, modifiers, evaluator,
            false, nullptr, false, evaluationEndTimeLimitMs,
            nullptr, false, false,
            simulationHorizonMs,
            conditionScript);
    const SearchResult authoritative = reference.get();
    if (cudaSeconds != nullptr) {
        *cudaSeconds = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - cudaStarted)
                               .count();
    }
    std::cout << label << " winner="
              << (cuda.winningIterationIndex
                          ? std::to_string(
                                    *cuda.winningIterationIndex)
                          : "baseline")
              << " seconds="
              << std::chrono::duration<double>(
                         std::chrono::steady_clock::now() - started)
                         .count()
              << std::endl;
    const bool mutationWinner =
            cuda.winningIterationIndex.has_value();
    if (requireMutationWinner && !mutationWinner) {
        std::cerr << label
                  << " did not exercise winning candidate data\n";
    }
    return SameAuthoritativeResult(authoritative, cuda, label) &&
            (!requireMutationWinner || mutationWinner);
}

bool CheckEquivalentDeletionPrefersFewerInputs(
        const char *packs,
        const char *replay) {
    OptionConfiguration deletion = DefaultModifier(
            forevertas::kInputDeletionModifierId);
    deletion.settings["minTimeMs"] = "10";
    deletion.settings["maxTimeMs"] = "5990";
    deletion.settings["steerEnabled"] = "true";
    deletion.settings["steerMaxCount"] = "4";
    deletion.settings["accelerateEnabled"] = "true";
    deletion.settings["accelerateMaxCount"] = "2";
    deletion.settings["brakeEnabled"] = "true";
    deletion.settings["brakeMaxCount"] = "2";

    OptionConfiguration stunt = DefaultEvaluator(
            forevertas::kStuntPointsEvaluationId);
    stunt.settings["targetTimeMs"] = "6000";

    const SearchResult baseline = Run(
            packs,
            replay,
            forevertas::PhysicsBackend::Reference,
            1u,
            0u,
            {deletion},
            stunt,
            false,
            nullptr,
            false);
    if (baseline.bestInputs.empty()) {
        std::cerr << "deletion equivalence fixture has no baseline inputs\n";
        return false;
    }

    constexpr std::uint64_t iterations = 128u;
    const SearchResult reference = Run(
            packs,
            replay,
            forevertas::PhysicsBackend::Reference,
            1u,
            iterations,
            {deletion},
            stunt,
            false,
            nullptr,
            false);
    const SearchResult optimized = Run(
            packs,
            replay,
            forevertas::PhysicsBackend::OptimizedCpu,
            1u,
            iterations,
            {deletion},
            stunt,
            false,
            nullptr,
            false);
    const SearchResult multiThreaded = Run(
            packs,
            replay,
            forevertas::PhysicsBackend::MultiThreadedCpu,
            4u,
            iterations,
            {deletion},
            stunt,
            false,
            nullptr,
            false);
    const SearchResult cuda = Run(
            packs,
            replay,
            forevertas::PhysicsBackend::Cuda,
            64u,
            iterations,
            {deletion},
            stunt,
            false,
            nullptr,
            false,
            std::nullopt,
            nullptr,
            false);

    const bool simplified =
            reference.winnerSource ==
                    forevertas::SearchWinnerSource::Mutation &&
            reference.bestScore == baseline.bestScore &&
            reference.bestInputs.size() < baseline.bestInputs.size() &&
            reference.mutationImprovementCount > 0u;
    if (!simplified) {
        std::cerr
                << "equivalent deletion did not simplify the reference run: "
                << "baseline_inputs=" << baseline.bestInputs.size()
                << " best_inputs=" << reference.bestInputs.size()
                << " baseline_score=" << baseline.bestScore
                << " best_score=" << reference.bestScore
                << " winner="
                << (reference.winnerSource ==
                                    forevertas::SearchWinnerSource::Mutation
                            ? "mutation" : "baseline")
                << '\n';
        return false;
    }

    bool okay = true;
    okay &= SameAuthoritativeResult(
            reference, optimized,
            "equivalent deletion optimized CPU");
    okay &= SameAuthoritativeResult(
            reference, multiThreaded,
            "equivalent deletion multi-threaded CPU");
    okay &= SameAuthoritativeResult(
            reference, cuda,
            "equivalent deletion CUDA");
    return okay;
}

bool CheckCancellation(const char *packs, const char *replay) {
    SearchRequest request{packs, replay};
    request.baseInputCommands = ReplayInputCommands(packs, replay);
    request.backend = forevertas::PhysicsBackend::Cuda;
    request.parallelSampleCount = 4096u;
    forevertas::SearchRunControl control;
    control.reuseLoadedSandbox = true;
    std::chrono::steady_clock::time_point mutationStarted{};
    control.progressChanged =
            [&](const forevertas::SearchProgress &progress) {
                if (progress.stage ==
                    forevertas::SearchProgressStage::Mutations) {
                    mutationStarted = std::chrono::steady_clock::now();
                }
            };
    control.cancellationRequested = [&]() {
        return mutationStarted.time_since_epoch().count() != 0 &&
                std::chrono::steady_clock::now() - mutationStarted >
                        std::chrono::milliseconds(5);
    };
    try {
        static_cast<void>(forevertas::RunSearch(request, &control));
    } catch (const forevertas::SearchCancelled &) {
        return true;
    }
    std::cerr << "running CUDA batch ignored cancellation\n";
    return false;
}

// The Distance target around walls on the GPU (tables built on the CPU,
// queried in the kernel) against the optimized CPU: the same winners and
// scores, to a checkpoint the window reaches or to the finish.
bool CheckDistanceAroundWallsParity(const char *packs, const char *replay,
                                    const std::string &event) {
    OptionConfiguration insertion = DefaultModifier(
            forevertas::kInputInsertionModifierId);
    insertion.settings["minTimeMs"] = "2000";
    insertion.settings["maxTimeMs"] = "6000";
    insertion.settings["steerMinCount"] = "1";
    insertion.settings["steerMaxCount"] = "2";
    OptionConfiguration distance = DefaultEvaluator(
            forevertas::kDistanceTargetEvaluationId);
    distance.settings["route"] =
            std::getenv("FTAS_DISTANCE_ROUTE") ? std::getenv("FTAS_DISTANCE_ROUTE") : "around";
    distance.settings["eventType"] = event;
    distance.settings["checkpointIndex"] = "2";
    distance.settings["minTimeMs"] = "1000";
    const std::uint32_t horizon = event == "finish" ? 70000u : 12000u;
    distance.settings["maxTimeMs"] = std::to_string(horizon);
    const auto run = [&](forevertas::PhysicsBackend backend, std::uint32_t batch) {
        const char *count = std::getenv("FTAS_DISTANCE_ITERATIONS");
        return Run(packs, replay, backend, batch, count ? std::stoull(count) : 6u, {insertion},
                   distance, false, nullptr,
                   false, std::nullopt, nullptr, false, false, horizon);
    };
    const auto started = std::chrono::steady_clock::now();
    const SearchResult cpu = run(forevertas::PhysicsBackend::OptimizedCpu, 1u);
    const auto cudaStarted = std::chrono::steady_clock::now();
    std::cout << "CPU done in " << std::chrono::duration<double>(cudaStarted - started).count()
              << " s, score " << cpu.bestScore << std::endl;
    const SearchResult cuda = run(forevertas::PhysicsBackend::Cuda, 4u);
    std::cout << "distance around walls to " << event << ": score " << cuda.bestScore
              << " (CPU " << cpu.bestScore << "), CPU "
              << std::chrono::duration<double>(cudaStarted - started).count() << " s, CUDA "
              << std::chrono::duration<double>(std::chrono::steady_clock::now() - cudaStarted)
                         .count()
              << " s" << std::endl;
    return SameAuthoritativeResult(cpu, cuda, "distance around walls to " + event);
}

bool CheckCalibration(const char *packs, const char *replay) {
    OptionConfiguration insertion = DefaultModifier(
            forevertas::kInputInsertionModifierId);
    insertion.settings["minTimeMs"] = "1000";
    insertion.settings["maxTimeMs"] = "1000";
    insertion.settings["steerMinCount"] = "1";
    insertion.settings["steerMaxCount"] = "1";
    insertion.settings["steerMaxHoldMs"] = "0";
    insertion.settings["steerOffsetMin"] = "0.1";
    insertion.settings["steerOffsetMax"] = "0.1";
    OptionConfiguration velocity = DefaultEvaluator(
            forevertas::kVelocityEvaluationId);
    velocity.settings["minTimeMs"] = "1010";
    velocity.settings["maxTimeMs"] = "1010";

    // Calibration starts from the device's resident threads (a power of two
    // from 1024 to 65536), whatever batch size the search was configured with,
    // then doubles from there.
    const auto calibrate = [&](std::uint32_t configuredBatchSize,
                               std::vector<std::uint32_t> &updates,
                               bool &completed) {
        return Run(packs,
                   replay,
                   forevertas::PhysicsBackend::Cuda,
                   configuredBatchSize,
                   3000000u,
                   {insertion},
                   velocity,
                   true,
                   &updates,
                   false,
                   std::nullopt,
                   &completed,
                   true);
    };
    std::vector<std::uint32_t> updates;
    bool calibrationCompleted = false;
    const SearchResult calibrated =
            calibrate(64u, updates, calibrationCompleted);
    std::vector<std::uint32_t> otherUpdates;
    bool otherCompleted = false;
    static_cast<void>(calibrate(16384u, otherUpdates, otherCompleted));
    const auto residentStart = [](std::uint32_t value) {
        return value >= 1024u && value <= 65536u &&
                (value & (value - 1u)) == 0u;
    };
    const bool grew = !updates.empty() &&
            std::any_of(updates.begin(), updates.end(),
                        [&updates](std::uint32_t value) {
                            return value > updates.front();
                        });
    if (updates.size() < 3u || !residentStart(updates.front()) ||
        otherUpdates.empty() || otherUpdates.front() != updates.front() ||
        !grew || !calibrationCompleted || !otherCompleted) {
        std::cerr
                << "real CUDA calibration depended on the configured "
                   "batch size, did not start at the device's resident "
                   "threads, did not grow, or did not complete; "
                   "completed="
                << calibrationCompleted << ',' << otherCompleted
                << " updates=";
        for (std::uint32_t update : updates) {
            std::cerr << update << ',';
        }
        std::cerr << " with 16384 configured=";
        for (std::uint32_t update : otherUpdates) {
            std::cerr << update << ',';
        }
        std::cerr << '\n';
        return false;
    }
    return calibrated.iterations != 0u &&
            calibrated.evaluatorCalls != 0u;
}

// One search on two GPUs (here twice this one): each takes its own candidates,
// both search, and what they report adds up.
// Two GPUs searching one target, sharing out the candidates: both search,
// none twice, and the pool finds improvements (a custom target's pool once
// waited for attempts GPUs never report, and never ranked one).
bool CheckGpuPool(const char *packs, const char *replay, const OptionConfiguration &target, const char *name) {
    OptionConfiguration steering = DefaultModifier(forevertas::kRandomSteeringModifierId);
    steering.settings["minTimeMs"] = "500";
    steering.settings["maxTimeMs"] = "2000";
    SearchRequest request{packs, replay};
    request.simulationHorizonMs = 2600u;
    request.baseInputCommands = ReplayInputCommands(packs, replay);
    request.backend = forevertas::PhysicsBackend::Cuda;
    request.parallelSampleCount = 2048u;
    request.searchAlgorithm.settings["autoPromoteBest"] = "true";
    request.modifiers = {steering};
    request.evaluationTarget = target;
    const std::vector<forevertas::SearchDevice> devices{
            {forevertas::PhysicsBackend::Cuda, 2048u, false, {}},
            {forevertas::PhysicsBackend::Cuda, 1024u, false, {}}};
    std::mutex mutex;
    std::vector<std::pair<std::uint64_t, std::uint32_t>> claimed;
    std::vector<std::uint64_t> workerIterations;
    std::uint64_t sharedBests = 0u;
    std::size_t smallestStack = SIZE_MAX;
    const forevertas::DeviceSearchRunner runner =
            [&](const SearchRequest &deviceRequest, const forevertas::SearchRunControl *control) {
                // a search thread's stack (Windows gives a thread 1 MB: a GPU
                // session's set-up overflowed it on an RX 9070 XT)
                std::size_t stack = forevertas::kSearchThreadStackBytes;
#if defined(__linux__)
                pthread_attr_t attributes;
                if (pthread_getattr_np(pthread_self(), &attributes) == 0) {
                    pthread_attr_getstacksize(&attributes, &stack);
                    pthread_attr_destroy(&attributes);
                }
#endif
                {
                    std::scoped_lock lock(mutex);
                    smallestStack = std::min(smallestStack, stack);
                }
                forevertas::SearchRunControl watched = *control;
                watched.claimIterations = [&, claim = control->claimIterations](std::uint32_t count) {
                    const std::uint64_t first = claim(count);
                    std::scoped_lock lock(mutex);
                    claimed.emplace_back(first, count);
                    return first;
                };
                watched.promotedBaselineInputs = [&, promoted = control->promotedBaselineInputs]() {
                    auto inputs = promoted();
                    if (inputs) {
                        std::scoped_lock lock(mutex);
                        ++sharedBests;
                    }
                    return inputs;
                };
                SearchResult result = forevertas::RunSearch(deviceRequest, &watched);
                std::scoped_lock lock(mutex);
                workerIterations.push_back(result.iterations);
                return result;
            };
    forevertas::SearchRunControl control;
    control.iterationLimit = 100000u;
    const auto started = std::chrono::steady_clock::now();
    const SearchResult result = forevertas::RunSearchOnDevices(request, devices, runner, &control);
    std::sort(claimed.begin(), claimed.end());
    bool disjoint = !claimed.empty();
    for (std::size_t i = 1u; i < claimed.size(); ++i) {
        disjoint &= claimed[i - 1u].first + claimed[i - 1u].second <= claimed[i].first;
    }
    std::uint64_t total = 0u;
    for (const std::uint64_t iterations : workerIterations) total += iterations;
    std::cout << "gpu pool (" << name << "): " << result.iterations << " attempts (" << workerIterations.size()
              << " workers), " << claimed.size() << " batches, " << result.mutationImprovementCount
              << " improvements, " << sharedBests << " shared bests offered, score " << result.bestScore
              << ", " << std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count()
              << " s" << std::endl;
    const bool okay = smallestStack >= forevertas::kSearchThreadStackBytes &&
            workerIterations.size() == 2u && workerIterations[0] != 0u && workerIterations[1] != 0u &&
            total == result.iterations && disjoint &&
            result.winnerSource == forevertas::SearchWinnerSource::Mutation &&
            result.mutationImprovementCount != 0u;
    if (!okay) {
        std::cerr << "GPU pool (" << name << "): workers " << workerIterations.size() << ", total " << total << " vs "
                  << result.iterations << ", disjoint " << disjoint << ", worker stack " << smallestStack
                  << " bytes\n";
    }
    return okay;
}

// Attempts per second for a few seconds, and the time outside the batches
// (with FOREVERTAS_CUDA_PROFILE=1 every batch's own time is printed).
bool MeasureThroughput(const char *packs, const char *replay, bool approximate, bool cpu, double seconds) {
    OptionConfiguration velocity = DefaultEvaluator(forevertas::kVelocityEvaluationId);
    velocity.settings["minTimeMs"] = "1000";
    velocity.settings["maxTimeMs"] = "1000";
    SearchRequest request{packs, replay};
    request.baseInputCommands = ReplayInputCommands(packs, replay);
    request.backend = cpu ? forevertas::PhysicsBackend::MultiThreadedCpu : forevertas::PhysicsBackend::Cuda;
    request.parallelSampleCount = cpu ? forevertas::DefaultCpuWorkerCount() : 12000u;
    // FTAS_BATCH=n: GPU batches of n (32768: what an automatic batch size gives approximate searches)
    if (const char *batch = std::getenv("FTAS_BATCH"); batch != nullptr && !cpu) {
        request.parallelSampleCount = static_cast<std::uint32_t>(std::strtoul(batch, nullptr, 10));
    }
    request.approximatePhysics = approximate;
    request.simulationHorizonMs = 5000u;
    const char *promote = std::getenv("FTAS_PROMOTE");
    request.searchAlgorithm.settings["autoPromoteBest"] =
            promote == nullptr || std::string(promote) != "0" ? "true" : "false";
    request.modifiers = {DefaultModifier(forevertas::kInputDeletionModifierId),
                         DefaultModifier(forevertas::kSmoothSteeringModifierId)};
    // FTAS_MODIFIERS=id,id,...: those passes (their defaults); FTAS_EVAL_MS: the velocity's moment (the passes' window
    // ends a tick before it); FTAS_WINDOW_FROM_MS: the window's start
    if (const char *ids = std::getenv("FTAS_MODIFIERS")) {
        request.modifiers.clear();
        std::stringstream list(ids);
        for (std::string id; std::getline(list, id, ',');) request.modifiers.push_back(DefaultModifier(id));
    }
    const long evaluationMs = std::getenv("FTAS_EVAL_MS") ? std::atol(std::getenv("FTAS_EVAL_MS")) : 1000;
    const long windowFromMs = std::getenv("FTAS_WINDOW_FROM_MS") ? std::atol(std::getenv("FTAS_WINDOW_FROM_MS")) : 10;
    velocity.settings["minTimeMs"] = velocity.settings["maxTimeMs"] = std::to_string(evaluationMs);
    request.simulationHorizonMs = static_cast<std::uint32_t>(std::max(5000L, evaluationMs + 1000L));
    for (OptionConfiguration &modifier : request.modifiers) {
        modifier.settings["minTimeMs"] = std::to_string(windowFromMs);
        modifier.settings["maxTimeMs"] = std::to_string(evaluationMs - 10);
    }
    request.evaluationTarget = velocity;
    forevertas::SearchRunControl control;
    std::chrono::steady_clock::time_point searching{};
    control.progressChanged = [&](const forevertas::SearchProgress &progress) {
        if (progress.stage == forevertas::SearchProgressStage::Mutations &&
            searching == std::chrono::steady_clock::time_point{}) {
            searching = std::chrono::steady_clock::now();
        }
    };
    std::uint64_t attemptsAtStop = 0u;
    std::uint64_t attemptsSoFar = 0u;
    std::chrono::steady_clock::time_point stoppedAt{};
    control.statisticsChanged = [&](const forevertas::SearchStatisticsUpdate &statistics) {
        attemptsSoFar = statistics.iterations;
    };
    std::uint64_t improvementsSoFar = 0u;
    std::uint64_t improvementsAtStop = 0u;
    control.liveChanged = [&](const forevertas::SearchLiveUpdate &live) {
        attemptsSoFar = live.iterations;
        improvementsSoFar = live.mutationImprovementCount;
    };
    control.stopRequested = [&]() {
        const bool stop = searching != std::chrono::steady_clock::time_point{} &&
                std::chrono::steady_clock::now() - searching > std::chrono::duration<double>(seconds);
        if (stop && stoppedAt == std::chrono::steady_clock::time_point{}) {
            stoppedAt = std::chrono::steady_clock::now();
            attemptsAtStop = attemptsSoFar;
            improvementsAtStop = improvementsSoFar;
        }
        return stop;
    };
    // FTAS_BASE_SECONDS=s: first a promoted search for s seconds; its best is this search's base run
    if (const char *baseSeconds = std::getenv("FTAS_BASE_SECONDS"); baseSeconds != nullptr && std::atof(baseSeconds) > 0.0) {
        SearchRequest first = request;
        first.searchAlgorithm.settings["autoPromoteBest"] = "true";
        forevertas::SearchRunControl firstControl;
        const auto firstStarted = std::chrono::steady_clock::now();
        const double firstSeconds = std::atof(baseSeconds);
        firstControl.stopRequested = [&]() {
            return std::chrono::steady_clock::now() - firstStarted > std::chrono::duration<double>(firstSeconds);
        };
        // FTAS_BASE_ATTEMPTS=n: that many attempts instead (the same base run every time)
        if (const char *attempts = std::getenv("FTAS_BASE_ATTEMPTS"); attempts != nullptr) {
            firstControl.stopRequested = {};
            firstControl.iterationLimit = std::strtoull(attempts, nullptr, 10);
        }
        const SearchResult based = forevertas::RunSearch(first, &firstControl);
        const forevertas::InputScriptParseResult parsed = forevertas::ParseInputScript(
                forevertas::FormatResultInputScript(based.bestInputs, request.evaluationTarget.id, based.bestState));
        if (!parsed) throw std::runtime_error(*parsed.error);
        request.baseInputCommands = parsed.commands;
        std::cout << "base run: the best of a promoted search, " << based.mutationImprovementCount << " improvements, "
                  << based.bestEvaluationDescription << std::endl;
    }
    // FTAS_ATTEMPTS=n: that many attempts instead of SECONDS (the same search every time)
    if (const char *attempts = std::getenv("FTAS_ATTEMPTS"); attempts != nullptr) {
        control.stopRequested = {};
        control.iterationLimit = std::strtoull(attempts, nullptr, 10);
    }
    // FTAS_END_AT_STOP=1 (seconds mode): the search is cancelled once the time is up, so the process ends without the
    // work after the search (the exact rebuild of the last best); only the rate while searching is printed
    if (const char *end = std::getenv("FTAS_END_AT_STOP");
        end != nullptr && std::string(end) == "1" && std::getenv("FTAS_ATTEMPTS") == nullptr) {
        control.cancellationRequested = [&]() { return stoppedAt != std::chrono::steady_clock::time_point{}; };
        try {
            forevertas::RunSearch(request, &control);
        } catch (const forevertas::SearchCancelled &) {
        }
        std::cout << (cpu ? "cpu " : "gpu ") << (approximate ? "approximate" : "exact") << ": " << attemptsAtStop
                  << " attempts in " << std::chrono::duration<double>(stoppedAt - searching).count()
                  << " s searching, " << improvementsAtStop << " improvements; while searching: "
                  << attemptsAtStop / std::chrono::duration<double>(stoppedAt - searching).count() << " per second" << std::endl;
        return attemptsAtStop != 0u;
    }
    const SearchResult result = forevertas::RunSearch(request, &control);
    if (std::getenv("FTAS_ATTEMPTS") != nullptr) {
        std::cout.precision(17);
        std::cout << "result: score " << result.bestScore << ", " << result.bestInputs.size() << " inputs, "
                  << result.mutationImprovementCount << " improvements, iteration "
                  << result.winningIterationIndex.value_or(0u) << std::endl;
    }
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - searching).count();
    std::cout << (cpu ? "cpu " : "gpu ") << (approximate ? "approximate" : "exact") << ": " << result.iterations << " attempts in "
              << elapsed << " s searching, " << result.iterations / elapsed << " per second, "
              << result.mutationImprovementCount << " improvements; while searching: "
              << attemptsAtStop / std::chrono::duration<double>(stoppedAt - searching).count() << " per second" << std::endl;
    return result.iterations != 0u;
}

void SetEnvironment(const char *name, const char *value) {
#if defined(_WIN32)
    _putenv_s(name, value == nullptr ? "" : value);
#else
    if (value == nullptr) {
        unsetenv(name);
    } else {
        setenv(name, value, 1);
    }
#endif
}

// The GPU search with its timelines in one launch a batch (twice), in slices
// of 13 ticks and in slices of the app's launch time: the same results, on
// long timelines and targets that end candidates early or late. One case, or
// all.
bool CheckSlicedLaunches(const char *packs, const char *replay, std::optional<std::size_t> only) {
    struct Case {
        std::string label;
        std::vector<OptionConfiguration> modifiers;
        OptionConfiguration evaluator;
        std::string condition;
        std::uint32_t horizonMs = 15000u;
        std::uint64_t attempts = 2048u;
        const std::vector<forevertas::ParsedInputCommand> *base = nullptr;
    };
    // (a base run that brakes from 4.20 s to 5.00 s: faster finishes to find)
    const forevertas::InputScriptParseResult braked = forevertas::ParseInputScript(
            forevertas::ExtractReplayInputScript(packs, replay) + "\n4.20 press down\n5.00 rel down\n");
    if (!braked) {
        throw std::runtime_error(*braked.error);
    }
    OptionConfiguration brake = DefaultModifier(forevertas::kExistingEventPerturbationModifierId);
    brake.settings["minTimeMs"] = "4000";
    brake.settings["maxTimeMs"] = "5720";
    brake.settings["minCount"] = "1";
    brake.settings["maxCount"] = "3";
    OptionConfiguration lateVelocity = DefaultEvaluator(forevertas::kVelocityEvaluationId);
    lateVelocity.settings["minTimeMs"] = "9000";
    lateVelocity.settings["maxTimeMs"] = "13000";
    OptionConfiguration custom = DefaultEvaluator(forevertas::kScriptedTargetEvaluationId);
    custom.settings["minTimeMs"] = "3000";
    custom.settings["maxTimeMs"] = "12000";
    custom.settings["script"] = "max car.speed\nmin car.y";
    OptionConfiguration insertion = DefaultModifier(forevertas::kInputInsertionModifierId);
    insertion.settings["minTimeMs"] = "1000";
    insertion.settings["maxTimeMs"] = "8000";
    const std::vector<Case> cases{
            {"precise finish", {brake}, DefaultEvaluator(forevertas::kPreciseFinishTimeEvaluationId), {}, 30000u,
             1024u, &braked.commands},
            {"late speed", {insertion, DefaultModifier(forevertas::kInputDeletionModifierId)}, lateVelocity, {}},
            {"checkpoint time", {DefaultModifier(forevertas::kExistingEventPerturbationModifierId)},
             DefaultEvaluator(forevertas::kCheckpointTimeEvaluationId), {}, 30000u, 1024u},
            {"custom target, two objectives", {DefaultModifier(forevertas::kSmoothSteeringModifierId)}, custom,
             "car.speed > 50"},
            {"distance", {DefaultModifier(forevertas::kRandomSteeringModifierId)},
             DefaultEvaluator(forevertas::kDistanceTargetEvaluationId), {}},
    };
    bool okay = true;
    for (std::size_t index = 0u; index < cases.size(); ++index) {
        if (only && *only != index) {
            continue;
        }
        const Case &search = cases[index];
        const auto run = [&](const char *launchMilliseconds, const char *sliceTicks) {
            SetEnvironment("FOREVERTAS_GPU_LAUNCH_MS", launchMilliseconds);
            SetEnvironment("FOREVERTAS_GPU_SLICE_TICKS", sliceTicks);
            // (no promotion: a promoted best becomes the base run when the CPU has rebuilt it, which
            // depends on timing)
            return Run(packs, replay, forevertas::PhysicsBackend::Cuda, 1024u, search.attempts, search.modifiers,
                       search.evaluator, false, nullptr, false, std::nullopt, nullptr, false, false, search.horizonMs,
                       search.condition, nullptr, search.base);
        };
        const auto started = std::chrono::steady_clock::now();
        const SearchResult whole = run("0", nullptr);
        const SearchResult again = run("0", nullptr);
        const SearchResult fixed = run(nullptr, "13");
        const SearchResult timed = run(nullptr, nullptr);
        SetEnvironment("FOREVERTAS_GPU_SLICE_TICKS", nullptr);
        const auto same = [&](const SearchResult &sliced, const std::string &label) {
            const bool counts = whole.totalMutationCount == sliced.totalMutationCount &&
                    whole.mutationImprovementCount == sliced.mutationImprovementCount;
            if (!counts) {
                std::cerr << label << ": mutations " << whole.totalMutationCount << "/"
                          << sliced.totalMutationCount << ", improvements " << whole.mutationImprovementCount
                          << "/" << sliced.mutationImprovementCount << '\n';
            }
            return SameAuthoritativeResult(whole, sliced, label) && counts;
        };
        const bool matched = same(again, search.label + ", whole launches again") &&
                same(fixed, search.label + ", 13-tick slices") &&
                same(timed, search.label + ", timed slices");
        std::cout << search.label << ": " << (matched ? "same" : "DIFFERENT") << ", winner "
                  << (whole.winningIterationIndex ? std::to_string(*whole.winningIterationIndex) : "baseline")
                  << ", " << whole.mutationImprovementCount << " improvements, "
                  << std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() << " s"
                  << std::endl;
        okay &= matched;
    }
    return okay;
}

bool CheckPreciseFinishParity(const char *packs, const char *replay) {
    constexpr std::uint64_t iterations = 32u;
    const std::vector<OptionConfiguration> modifiers{
            DefaultModifier(
                    forevertas::kRandomSteeringModifierId)};
    const OptionConfiguration evaluator = DefaultEvaluator(
            forevertas::kPreciseFinishTimeEvaluationId);
    std::future<SearchResult> referenceFuture = std::async(
            std::launch::async,
            [=]() {
                return Run(
                        packs,
                        replay,
                        forevertas::PhysicsBackend::Reference,
                        1u,
                        iterations,
                        modifiers,
                        evaluator,
                        false, nullptr, false, std::nullopt,
                        nullptr, false, true, 30000u);
            });
    std::future<SearchResult> optimizedFuture = std::async(
            std::launch::async,
            [=]() {
                return Run(
                        packs,
                        replay,
                        forevertas::PhysicsBackend::OptimizedCpu,
                        1u,
                        iterations,
                        modifiers,
                        evaluator,
                        false, nullptr, false, std::nullopt,
                        nullptr, false, true, 30000u);
            });
    const SearchResult cuda = Run(
            packs,
            replay,
            forevertas::PhysicsBackend::Cuda,
            static_cast<std::uint32_t>(iterations),
            iterations,
            modifiers,
            evaluator,
            false, nullptr, false, std::nullopt,
            nullptr, false, true, 30000u);
    const SearchResult reference = referenceFuture.get();
    const SearchResult optimized = optimizedFuture.get();
    // The probe's first batch has to find a faster finish whatever the
    // replay: its base run brakes from 4.20 s to 5.00 s, and toggling that
    // brake press off gives back the replay's own (faster) finish.
    forevertas::InputScriptParseResult brakedReplay =
            forevertas::ParseInputScript(
                    forevertas::ExtractReplayInputScript(packs, replay) +
                    "\n4.20 press down\n5.00 rel down\n");
    if (!brakedReplay) {
        throw std::runtime_error(*brakedReplay.error);
    }
    OptionConfiguration promotionModifier = DefaultModifier(
            forevertas::kExistingEventPerturbationModifierId);
    promotionModifier.settings["minTimeMs"] = "4000";
    promotionModifier.settings["maxTimeMs"] = "5720";
    promotionModifier.settings["minCount"] = "1";
    promotionModifier.settings["maxCount"] = "3";
    const SearchResult promotionProbe = Run(
            packs,
            replay,
            forevertas::PhysicsBackend::Cuda,
            40000u,
            40001u,
            {promotionModifier},
            evaluator,
            false, nullptr, false, std::nullopt,
            nullptr, false, true, 30000u, {}, nullptr,
            &brakedReplay.commands);
    if (promotionProbe.iterations != 40001u ||
        promotionProbe.mutationImprovementCount == 0u ||
        !promotionProbe.winningIterationIndex) {
        std::cerr << "precise finish CUDA did not exercise auto-promotion "
                     "and its seeded follow-up batch\n";
        return false;
    }
    const auto exactFinishResult =
            [](const SearchResult &result, const char *label) {
                if (!result.bestState.raceCompleted ||
                    !result.bestState.finishTime.has_value() ||
                    !result.bestState.finishTime->IsValid()) {
                    std::cerr << label
                              << " did not expose an exact finish interval\n";
                    return false;
                }
                const std::uint64_t upperBoundNs =
                        result.bestState.finishTime->upperBoundNs;
                const bool exactScore =
                        result.bestScore ==
                                static_cast<double>(upperBoundNs) &&
                        result.bestEvaluationTimeMs ==
                                static_cast<double>(upperBoundNs) /
                                        1000000.0;
                if (!exactScore) {
                    std::cerr << label
                              << " score does not match its finish interval\n";
                }
                return exactScore;
            };
    return exactFinishResult(reference, "precise finish reference") &&
            exactFinishResult(
                    optimized, "precise finish optimized CPU") &&
            exactFinishResult(cuda, "precise finish CUDA") &&
            SameAuthoritativeResult(
                   reference, optimized, "precise finish optimized CPU") &&
            SameAuthoritativeResult(
                    reference, cuda, "precise finish CUDA");
}

bool CheckUnchangedIncumbentIsNotReconstructed(const char *packs,
                                                const char *replay) {
    std::uint64_t resolutions = 0u;
    static_cast<void>(Run(
            packs,
            replay,
            forevertas::PhysicsBackend::Cuda,
            32u,
            64u,
            {DefaultModifier(
                    forevertas::kExistingEventPerturbationModifierId)},
            DefaultEvaluator(forevertas::kVelocityEvaluationId),
            false,
            nullptr,
            false,
            std::nullopt,
            nullptr,
            false,
            false,
            forevertas::kDefaultSimulationHorizonMs,
            "iterations = 0",
            &resolutions));
    if (resolutions != 1u) {
        std::cerr << "unchanged CUDA incumbent was reconstructed "
                  << resolutions << " times instead of once\n";
        return false;
    }
    return true;
}

bool CheckCheckpointConditionParity(const char *packs,
                                    const char *replay) {
    OptionConfiguration velocity = DefaultEvaluator(
            forevertas::kVelocityEvaluationId);
    velocity.settings["minTimeMs"] = "1000";
    velocity.settings["maxTimeMs"] = "1000";
    OptionConfiguration random = DefaultModifier(
            forevertas::kRandomSteeringModifierId);
    random.settings["minTimeMs"] = "0";
    random.settings["maxTimeMs"] = "0";
    constexpr std::uint32_t probeHorizonMs = 60000u;
    const SearchResult probe = Run(
            packs,
            replay,
            forevertas::PhysicsBackend::Reference,
            1u,
            0u,
            {random},
            velocity,
            false,
            nullptr,
            true,
            std::nullopt,
            nullptr,
            false,
            false,
            probeHorizonMs);
    const auto checkpoint = std::find_if(
            probe.bestTimeline.begin(),
            probe.bestTimeline.end(),
            [](const forevertas::SearchTimelineFrame &frame) {
                return frame.checkpointsCollected > 0u;
            });
    if (checkpoint == probe.bestTimeline.end()) {
        std::cerr << "checkpoint condition fixture did not collect a checkpoint\n";
        return false;
    }

    OptionConfiguration atCheckpoint = velocity;
    atCheckpoint.settings["minTimeMs"] =
            std::to_string(checkpoint->timeMs);
    atCheckpoint.settings["maxTimeMs"] =
            std::to_string(checkpoint->timeMs);
    const std::string condition =
            "car.cps = " + std::to_string(checkpoint->checkpointsCollected);
    const std::uint32_t horizonMs = static_cast<std::uint32_t>(
            std::max<std::int64_t>(
                    checkpoint->timeMs +
                            static_cast<std::int64_t>(
                                    forevertas::kSearchTickDurationMs),
                    1000));
    const auto run = [&](forevertas::PhysicsBackend backend) {
        return Run(
                packs,
                replay,
                backend,
                backend == forevertas::PhysicsBackend::Cuda ? 32u : 1u,
                0u,
                {random},
                atCheckpoint,
                false,
                nullptr,
                false,
                std::nullopt,
                nullptr,
                false,
                false,
                horizonMs,
                condition);
    };
    const SearchResult reference = run(
            forevertas::PhysicsBackend::Reference);
    const SearchResult optimized = run(
            forevertas::PhysicsBackend::OptimizedCpu);
    const SearchResult cudaRegular = run(
            forevertas::PhysicsBackend::Cuda);
    return SameAuthoritativeResult(
                   reference, optimized,
                   "checkpoint condition optimized CPU") &&
            SameAuthoritativeResult(
                    reference, cudaRegular,
                    "checkpoint condition CUDA");
}

// car.localvel in a condition: a velocity search at 1 s that only counts a
// car driving forward (its velocity along its own +Z) finds the same best on
// every backend (the CPU backends read it as 0 everywhere). Then the other
// condition values, burnouts, and a custom target's time.
bool CheckLocalVelocityConditionParity(const char *packs, const char *replay) {
    OptionConfiguration velocity = DefaultEvaluator(forevertas::kVelocityEvaluationId);
    velocity.settings["minTimeMs"] = "1000";
    velocity.settings["maxTimeMs"] = "1000";
    OptionConfiguration random = DefaultModifier(forevertas::kRandomSteeringModifierId);
    random.settings["minTimeMs"] = "0";
    random.settings["maxTimeMs"] = "900";
    const auto run = [&](forevertas::PhysicsBackend backend, const std::string &condition) {
        std::cout << "  " << (backend == forevertas::PhysicsBackend::Cuda ? "CUDA"
                              : backend == forevertas::PhysicsBackend::Reference ? "Reference" : "Optimized CPU")
                  << ", " << condition << std::endl;
        return Run(packs, replay, backend, backend == forevertas::PhysicsBackend::Cuda ? 32u : 1u, 32u,
                   {random}, velocity, false, nullptr, false, std::nullopt, nullptr, false, false, 1010u,
                   condition);
    };
    bool okay = true;
    // and the tick's inputs, race time and map counts (race.time = 1: the
    // evaluated tick, the same on every backend)
    for (const std::string condition : {"car.localvel.z > 1", "car.localvel.x > 0",
                                        "race.time = 1 AND map.laps = 1 AND map.cps > 0",
                                        "input.accelerate = 1 AND input.brake = 0", "input.steer > 0",
                                        "abs(car.vel.x) < 50 AND round(kmh(car.speed)) > 10",
                                        "max(car.y, 0) - min(car.y, 0) >= 0 AND sqrt(car.speed * car.speed) > 1"}) {
        const SearchResult reference = run(forevertas::PhysicsBackend::Reference, condition);
        const SearchResult optimized = run(forevertas::PhysicsBackend::OptimizedCpu, condition);
        const SearchResult cuda = run(forevertas::PhysicsBackend::Cuda, condition);
        std::cout << "local velocity condition \"" << condition << "\": best " << reference.bestScore << " ("
                  << reference.bestEvaluationDescription << ")\n";
        okay &= SameAuthoritativeResult(reference, optimized, "local velocity optimized CPU: " + condition) &&
                SameAuthoritativeResult(reference, cuda, "local velocity CUDA: " + condition);
    }
    // the tick's race time and inputs, as the Time target's earliest moment
    OptionConfiguration time = DefaultEvaluator(forevertas::kTimeEvaluationId);
    time.settings["minTimeMs"] = "0";
    time.settings["maxTimeMs"] = "2000";
    for (const std::string condition : {"race.time >= 0.5 AND input.accelerate = 1", "input.steer < -1000",
                                        "round(sqrt(race.time) * 10) >= 7 AND abs(min(input.steer, 0)) > 1000"}) {
        const auto timed = [&](forevertas::PhysicsBackend backend) {
            return Run(packs, replay, backend, backend == forevertas::PhysicsBackend::Cuda ? 32u : 1u, 32u,
                       {random}, time, false, nullptr, false, std::nullopt, nullptr, false, false, 2010u, condition);
        };
        const SearchResult reference = timed(forevertas::PhysicsBackend::Reference);
        const SearchResult optimized = timed(forevertas::PhysicsBackend::OptimizedCpu);
        const SearchResult cuda = timed(forevertas::PhysicsBackend::Cuda);
        std::cout << "time condition \"" << condition << "\": " << reference.bestEvaluationDescription << "\n";
        okay &= SameAuthoritativeResult(reference, optimized, "time optimized CPU: " + condition) &&
                SameAuthoritativeResult(reference, cuda, "time CUDA: " + condition);
    }
    // car.burnout and car.burnout_phase: throttle and brake from the start (a
    // burnout: spinning for 1 s, then fading out), the earliest tick of each
    const forevertas::InputScriptParseResult burnout = forevertas::ParseInputScript(
            forevertas::ExtractReplayInputScript(packs, replay) + "\n0 press up\n0 press down\n0.60 rel down\n");
    if (!burnout) throw std::runtime_error(*burnout.error);
    for (const std::string condition : {"car.burnout = 1 AND input.steer > 0", "car.burnout_phase = 3",
                                        "car.burnout = 0 AND race.time > 0.2"}) {
        const auto timed = [&](forevertas::PhysicsBackend backend) {
            return Run(packs, replay, backend, backend == forevertas::PhysicsBackend::Cuda ? 32u : 1u, 32u,
                       {random}, time, false, nullptr, false, std::nullopt, nullptr, false, false, 2010u, condition,
                       nullptr, &burnout.commands);
        };
        const SearchResult reference = timed(forevertas::PhysicsBackend::Reference);
        const SearchResult optimized = timed(forevertas::PhysicsBackend::OptimizedCpu);
        const SearchResult cuda = timed(forevertas::PhysicsBackend::Cuda);
        std::cout << "burnout condition \"" << condition << "\": " << reference.bestEvaluationDescription << "\n";
        okay &= SameAuthoritativeResult(reference, optimized, "burnout optimized CPU: " + condition) &&
                SameAuthoritativeResult(reference, cuda, "burnout CUDA: " + condition);
    }
    // a custom target's time is when its best was reached: the top speed of a
    // run braking from 1 s comes before the end of its window
    const forevertas::InputScriptParseResult braking = forevertas::ParseInputScript(
            forevertas::ExtractReplayInputScript(packs, replay) + "\n1.00 press down\n");
    if (!braking) throw std::runtime_error(*braking.error);
    OptionConfiguration custom = DefaultEvaluator(forevertas::kScriptedTargetEvaluationId);
    custom.settings["minTimeMs"] = "500";
    custom.settings["maxTimeMs"] = "1500";
    custom.settings["script"] = "max car.speed";
    const auto topSpeed = [&](forevertas::PhysicsBackend backend) {
        return Run(packs, replay, backend, backend == forevertas::PhysicsBackend::Cuda ? 32u : 1u, 32u, {random},
                   custom, false, nullptr, false, std::nullopt, nullptr, false, false, 1510u, {}, nullptr,
                   &braking.commands);
    };
    const SearchResult reference = topSpeed(forevertas::PhysicsBackend::Reference);
    const SearchResult optimized = topSpeed(forevertas::PhysicsBackend::OptimizedCpu);
    const SearchResult cuda = topSpeed(forevertas::PhysicsBackend::Cuda);
    std::cout << "custom target time: " << reference.bestEvaluationTimeMs << " ms ("
              << reference.bestEvaluationDescription << ")\n";
    okay &= SameAuthoritativeResult(reference, optimized, "custom target time optimized CPU") &&
            SameAuthoritativeResult(reference, cuda, "custom target time CUDA");
    if (!(reference.bestEvaluationTimeMs < 1500.0)) {
        std::cerr << "custom target time was the end of its window\n";
        okay = false;
    }
    return okay;
}

// A wheel's geometry: its shape where the body and its suspension have it
// (the body's own origin, which the suspension moves it from), as a custom
// target and in a condition, the same on every backend.
bool CheckWheelGeometryParity(const char *packs, const char *replay) {
    OptionConfiguration random = DefaultModifier(forevertas::kRandomSteeringModifierId);
    random.settings["minTimeMs"] = "0";
    random.settings["maxTimeMs"] = "900";
    const forevertas::InputScriptParseResult braking = forevertas::ParseInputScript(
            forevertas::ExtractReplayInputScript(packs, replay) + "\n1.00 press down\n");
    if (!braking) throw std::runtime_error(*braking.error);
    OptionConfiguration custom = DefaultEvaluator(forevertas::kScriptedTargetEvaluationId);
    custom.settings["minTimeMs"] = "500";
    custom.settings["maxTimeMs"] = "1500";
    bool okay = true;
    for (const auto &[script, condition] :
         {std::pair<std::string, std::string>{"min distance(car.wheels.frontleft.geometry, car.position)", ""},
          {"max car.speed", "distance(car.position, car.wheels.backright.geometry) > 0.5"}}) {
        OptionConfiguration wheel = custom;
        wheel.settings["script"] = script;
        const auto measured = [&](forevertas::PhysicsBackend backend) {
            return Run(packs, replay, backend, backend == forevertas::PhysicsBackend::Cuda ? 32u : 1u, 32u, {random},
                       wheel, false, nullptr, false, std::nullopt, nullptr, false, false, 1510u, condition, nullptr,
                       &braking.commands);
        };
        const SearchResult wheelReference = measured(forevertas::PhysicsBackend::Reference);
        const SearchResult wheelOptimized = measured(forevertas::PhysicsBackend::OptimizedCpu);
        const SearchResult wheelCuda = measured(forevertas::PhysicsBackend::Cuda);
        std::cout << "wheel geometry \"" << script << "\" \"" << condition << "\": " << wheelReference.bestScore
                  << " (" << wheelReference.bestEvaluationDescription << ")\n";
        okay &= SameAuthoritativeResult(wheelReference, wheelOptimized, "wheel geometry optimized CPU: " + script) &&
                SameAuthoritativeResult(wheelReference, wheelCuda, "wheel geometry CUDA: " + script);
        // the approximate engine places a wheel from its suspension: close, not the same
        for (const auto backend : {forevertas::PhysicsBackend::OptimizedCpu, forevertas::PhysicsBackend::Cuda}) {
            const SearchResult approximate =
                    Run(packs, replay, backend, backend == forevertas::PhysicsBackend::Cuda ? 32u : 1u, 32u, {random},
                        wheel, false, nullptr, false, std::nullopt, nullptr, false, false, 1510u, condition, nullptr,
                        &braking.commands, true);
            std::cout << "  approximate " << (backend == forevertas::PhysicsBackend::Cuda ? "CUDA" : "CPU") << ": "
                      << approximate.bestScore << " (" << approximate.bestEvaluationDescription << ")\n";
            if (!(std::abs(approximate.bestScore - wheelReference.bestScore) < 0.05)) {
                std::cerr << "wheel geometry approximate: " << approximate.bestScore << ", exact "
                          << wheelReference.bestScore << '\n';
                okay = false;
            }
        }
    }
    return okay;
}

// car.prev. of the car's own values (revs, gear, wheels): read as the
// previous tick left them, the same best on every backend. CASE: one of
// the three only (each under a minute).
bool CheckPreviousValuesParity(const char *packs, const char *replay, std::optional<std::size_t> only) {
    OptionConfiguration random = DefaultModifier(forevertas::kRandomSteeringModifierId);
    random.settings["minTimeMs"] = "0";
    random.settings["maxTimeMs"] = "900";
    OptionConfiguration custom = DefaultEvaluator(forevertas::kScriptedTargetEvaluationId);
    custom.settings["minTimeMs"] = "300";
    custom.settings["maxTimeMs"] = "3000";
    bool okay = true;
    const std::pair<std::string, std::string> cases[] = {
            {"max car.rpm - car.prev.rpm", ""},
            {"max car.speed", "car.prev.gear < car.gear"},
            {"min car.turning_rate", "car.prev.wheels.frontleft.groundcontact + car.prev.wheels.backright.is_sliding + "
                                     "car.prev.sliding + car.prev.cps >= 1 and car.prev.wheels.backleft.surface >= 0"}};
    for (std::size_t index = 0; index < std::size(cases); ++index) {
        if (only && *only != index) continue;
        const auto &[script, condition] = cases[index];
        OptionConfiguration previous = custom;
        previous.settings["script"] = script;
        const auto run = [&](forevertas::PhysicsBackend backend, bool approximate) {
            return Run(packs, replay, backend, backend == forevertas::PhysicsBackend::Cuda ? 32u : 1u, 32u, {random},
                       previous, false, nullptr, false, std::nullopt, nullptr, false, false, 3010u, condition, nullptr,
                       nullptr, approximate);
        };
        const SearchResult reference = run(forevertas::PhysicsBackend::Reference, false);
        const SearchResult optimized = run(forevertas::PhysicsBackend::OptimizedCpu, false);
        const SearchResult cuda = run(forevertas::PhysicsBackend::Cuda, false);
        std::cout << "previous values \"" << script << "\" \"" << condition << "\": " << reference.bestScore << " ("
                  << reference.bestEvaluationDescription << ")\n";
        okay &= SameAuthoritativeResult(reference, optimized, "previous values optimized CPU: " + script) &&
                SameAuthoritativeResult(reference, cuda, "previous values CUDA: " + script);
        // the approximate engine (its CPU search and its GPU judge): close, not the same
        for (const auto backend : {forevertas::PhysicsBackend::OptimizedCpu, forevertas::PhysicsBackend::Cuda}) {
            const SearchResult approximate = run(backend, true);
            std::cout << "  approximate " << (backend == forevertas::PhysicsBackend::Cuda ? "CUDA" : "CPU") << ": "
                      << approximate.bestScore << " (" << approximate.bestEvaluationDescription << ")\n";
            if (!(std::abs(approximate.bestScore - reference.bestScore) <=
                  0.05 * std::max(1.0, std::abs(reference.bestScore)))) {
                std::cerr << "previous values approximate: " << approximate.bestScore << ", exact "
                          << reference.bestScore << '\n';
                okay = false;
            }
        }
    }
    return okay;
}

// The conditions' windowed rules (always/once): a velocity search whose
// attempts only count when they steer hard right once in a window and keep
// their sideways speed low all through another, the same best on every
// backend.
bool CheckConditionWindowsParity(const char *packs, const char *replay) {
    if (std::getenv("FTAS_LOG") != nullptr) forevertas::diagnostics::UseLogFile(stderr);
    OptionConfiguration velocity = DefaultEvaluator(forevertas::kVelocityEvaluationId);
    velocity.settings["minTimeMs"] = "1000";
    velocity.settings["maxTimeMs"] = "1000";
    OptionConfiguration random = DefaultModifier(forevertas::kRandomSteeringModifierId);
    random.settings["minTimeMs"] = "0";
    random.settings["maxTimeMs"] = "900";
    bool okay = true;
    for (const std::string condition : {"once 0.2-0.8: input.steer > 30000", "always 0.1-1.2: abs(car.localvel.x) < 4",
                                        "kmh(car.speed) > 10\nonce 0.3-0.6: input.steer < -20000\nalways 0.95-1.5: car.y > 0"}) {
        const auto run = [&](forevertas::PhysicsBackend backend) {
            return Run(packs, replay, backend, backend == forevertas::PhysicsBackend::Cuda ? 32u : 1u, 32u, {random},
                       velocity, false, nullptr, false, std::nullopt, nullptr, false, false, 1600u, condition);
        };
        const SearchResult reference = run(forevertas::PhysicsBackend::Reference);
        const SearchResult optimized = run(forevertas::PhysicsBackend::OptimizedCpu);
        const SearchResult cuda = run(forevertas::PhysicsBackend::Cuda);
        std::cout << "windowed condition \"" << condition << "\": best " << reference.bestScore << " ("
                  << reference.bestEvaluationDescription << ")\n";
        okay &= SameAuthoritativeResult(reference, optimized, "windowed condition optimized CPU: " + condition) &&
                SameAuthoritativeResult(reference, cuda, "windowed condition CUDA: " + condition);
        // the approximate engine (its CPU search and its GPU judge): close, not the same
        for (const auto backend : {forevertas::PhysicsBackend::OptimizedCpu, forevertas::PhysicsBackend::Cuda}) {
            const SearchResult approximate =
                    Run(packs, replay, backend, backend == forevertas::PhysicsBackend::Cuda ? 32u : 1u, 32u, {random},
                        velocity, false, nullptr, false, std::nullopt, nullptr, false, false, 1600u, condition, nullptr,
                        nullptr, true);
            std::cout << "  approximate " << (backend == forevertas::PhysicsBackend::Cuda ? "CUDA" : "CPU") << ": "
                      << approximate.bestScore << " (" << approximate.bestEvaluationDescription << ")\n";
            if (!(std::abs(approximate.bestScore - reference.bestScore) < 0.5)) {
                std::cerr << "windowed condition approximate: " << approximate.bestScore << ", exact "
                          << reference.bestScore << '\n';
                okay = false;
            }
        }
    }
    return okay;
}

SearchResult RunFixedScript(const char *packs,
                            const char *scenario,
                            const std::string &script,
                            forevertas::PhysicsBackend backend,
                            std::uint32_t horizonMs) {
    const forevertas::InputScriptParseResult parsed =
            forevertas::ParseInputScript(script);
    if (!parsed) throw std::runtime_error(*parsed.error);
    SearchRequest request{packs, scenario};
    request.baseInputCommands = parsed.commands;
    request.backend = backend;
    request.parallelSampleCount = 1u;
    request.simulationHorizonMs = horizonMs;
    request.evaluationTarget =
            DefaultEvaluator(forevertas::kPreciseFinishTimeEvaluationId);
    forevertas::SearchRunControl control;
    control.iterationLimit = 0u;
    control.sampleBestTimeline = true;
    return forevertas::RunSearch(request, &control);
}

struct RawFrame {
    std::uint64_t timeMs = 0u;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    bool completed = false;
    std::optional<std::uint32_t> finishTimeMs;
};

std::vector<RawFrame> SimulateFixedScript(
        const char *packs,
        const char *scenario,
        const std::vector<forevertas::SandboxInputEvent> &inputs,
        forevertas::PhysicsBackend backend,
        std::uint32_t horizonMs) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    PhysicsSandboxOptions options;
    options.backend = forevertas::ToForeverValidatorBackend(backend);
    options.tickDurationMs = forevertas::kSearchTickDurationMs;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = horizonMs;
    auto source = OpenInstalledPackDirectory(packs);
    if (!source) throw std::runtime_error("could not open Packs directory");
    auto created = CreatePhysicsSandbox(std::move(source).Value(), options);
    if (!created) throw std::runtime_error("could not create raw sandbox");
    PhysicsSandbox sandbox = std::move(created).Value();
    const ReplayIdentity identity{scenario};
    auto bytes = forevertas::ReadReplayFileUtf8(scenario, identity);
    if (!bytes) throw std::runtime_error("could not read raw scenario");
    AssetBytes scenarioBytes = std::move(bytes).Value();
    if (auto loaded = sandbox.LoadScenario(
                {scenarioBytes.data(), scenarioBytes.size()}, identity);
        !loaded) {
        throw std::runtime_error(
                "could not load raw scenario: " +
                loaded.Error().diagnostic + " " +
                loaded.Error().validationError.diagnostic);
    }
    if (!sandbox.ReplaceInputs(inputs)) {
        throw std::runtime_error("could not install raw sandbox inputs");
    }
    auto read = sandbox.ReadState();
    if (!read) throw std::runtime_error("could not read raw sandbox state");
    PhysicsSandboxStateView state = read.Value();
    std::vector<RawFrame> frames;
    frames.reserve(horizonMs / forevertas::kSearchTickDurationMs + 1u);
    const auto append = [&]() {
        frames.push_back({state.timeMs,
                          state.car.position.x,
                          state.car.position.y,
                          state.car.position.z,
                          state.raceCompleted,
                          state.finishTimeMs});
    };
    append();
    while (state.timeMs < horizonMs && !state.raceCompleted) {
        auto advanced = sandbox.AdvanceTicks(1u);
        if (!advanced) {
            const PhysicsSandboxError &error = advanced.Error();
            throw std::runtime_error(
                    "raw simulation failed at " +
                    std::to_string(state.timeMs) + " ms: " +
                    error.diagnostic + " " +
                    error.validationError.diagnostic);
        }
        state = advanced.Value();
        append();
    }
    return frames;
}

bool DiagnoseFixedScript(const char *packs,
                         const char *scenario,
                         const char *scriptPath,
                         std::uint32_t horizonMs) {
    std::ifstream file(scriptPath, std::ios::binary);
    if (!file) throw std::runtime_error("could not read input script");
    const std::string script(std::istreambuf_iterator<char>(file), {});
    const std::array<std::pair<const char *, SearchResult>, 3> results{{
            {"reference", RunFixedScript(packs, scenario, script,
                    forevertas::PhysicsBackend::Reference, horizonMs)},
            {"optimized", RunFixedScript(packs, scenario, script,
                    forevertas::PhysicsBackend::OptimizedCpu, horizonMs)},
            {"cuda", RunFixedScript(packs, scenario, script,
                    forevertas::PhysicsBackend::Cuda, horizonMs)},
    }};
    for (const auto &[name, result] : results) {
        const auto finish = result.bestTimeline.empty()
                ? std::optional<std::uint32_t>{}
                : result.bestTimeline.back().finishTimeMs;
        std::cout << name << " finish="
                  << (finish ? std::to_string(*finish) : "none")
                  << " completed=" << result.bestState.raceCompleted
                  << " score=" << std::setprecision(17) << result.bestScore
                  << " evaluation_time=" << result.bestEvaluationTimeMs
                  << " time=" << result.bestState.timeMs
                  << " position=" << result.bestState.car.position.x << ","
                  << result.bestState.car.position.y << ","
                  << result.bestState.car.position.z << "\n";
    }
    const std::array<std::pair<const char *, std::vector<RawFrame>>, 3>
            rawResults{{
                    {"reference-raw", SimulateFixedScript(
                         packs, scenario, results.front().second.bestInputs,
                         forevertas::PhysicsBackend::Reference, horizonMs)},
                    {"optimized-raw", SimulateFixedScript(
                         packs, scenario, results.front().second.bestInputs,
                         forevertas::PhysicsBackend::OptimizedCpu, horizonMs)},
                    {"cuda-raw", SimulateFixedScript(
                         packs, scenario, results.front().second.bestInputs,
                         forevertas::PhysicsBackend::Cuda, horizonMs)},
            }};
    const auto &reference = rawResults.front().second;
    bool okay = true;
    for (std::size_t resultIndex = 1u; resultIndex < rawResults.size();
         ++resultIndex) {
        const auto &candidate = rawResults[resultIndex].second;
        const std::size_t common = std::min(reference.size(), candidate.size());
        std::size_t first = common;
        for (std::size_t index = 0u; index < common; ++index) {
            const auto &left = reference[index];
            const auto &right = candidate[index];
            if (left.x != right.x || left.y != right.y || left.z != right.z ||
                left.completed != right.completed ||
                left.finishTimeMs != right.finishTimeMs) {
                first = index;
                break;
            }
        }
        if (first != common || reference.size() != candidate.size()) {
            okay = false;
            std::cerr << rawResults[resultIndex].first
                      << " first divergence tick="
                      << first << " time="
                      << (first < common ? reference[first].timeMs : -1)
                      << " reference_frames=" << reference.size()
                      << " candidate_frames=" << candidate.size();
            if (first < common) {
                std::cerr << " reference_position="
                          << reference[first].x << ","
                          << reference[first].y << ","
                          << reference[first].z
                          << " candidate_position="
                          << candidate[first].x << ","
                          << candidate[first].y << ","
                          << candidate[first].z;
            }
            std::cerr << "\n";
        }
    }
    return okay;
}

SearchResult RunMismatchMutation(const char *packs,
                                 const char *scenario,
                                 const std::string &script,
                                 forevertas::PhysicsBackend backend,
                                 std::uint64_t iterations = 1u) {
    const forevertas::InputScriptParseResult parsed =
            forevertas::ParseInputScript(script);
    if (!parsed) throw std::runtime_error(*parsed.error);
    SearchRequest request{packs, scenario};
    request.baseInputCommands = parsed.commands;
    request.backend = backend;
    request.parallelSampleCount = backend == forevertas::PhysicsBackend::Cuda
            ? static_cast<std::uint32_t>(
                      std::min<std::uint64_t>(iterations, 40000u))
            : 1u;
    request.simulationHorizonMs = 25000u;
    request.searchAlgorithm.settings["autoPromoteBest"] = "true";
    OptionConfiguration modifier = DefaultModifier(
            forevertas::kExistingEventPerturbationModifierId);
    modifier.settings = {{"minTimeMs", "4000"},
                         {"maxTimeMs", "8500"},
                         {"minCount", "1"},
                         {"maxCount", "12"},
                         {"maxTimeShiftMs", "100"},
                         {"steerMode", "delta"},
                         {"steerDeltaMin", "-1"},
                         {"steerDeltaMax", "1"},
                         {"steerAbsoluteMin", "-1"},
                         {"steerAbsoluteMax", "1"},
                         {"toggleAccelerate", "false"},
                         {"toggleBrake", "true"},
                         {"seed", "3837657081"}};
    request.modifiers = {std::move(modifier)};
    request.evaluationTarget =
            DefaultEvaluator(forevertas::kVelocityEvaluationId);
    request.evaluationTarget.settings["minTimeMs"] = "10000";
    request.evaluationTarget.settings["maxTimeMs"] = "10000";
    const forevertas::ConditionCompileResult condition =
            forevertas::CompileConditionScript("iterations > 0");
    if (condition.error) throw std::runtime_error(*condition.error);
    request.condition = condition.program;
    forevertas::SearchRunControl control;
    control.iterationLimit = iterations;
    control.sampleBestTimeline = true;
    control.reuseLoadedSandbox = true;
    return forevertas::RunSearch(request, &control);
}

bool DiagnoseMutationBackend(const char *packs,
                             const char *scenario,
                             const char *scriptPath,
                             const char *backendName,
                             std::uint64_t iterations) {
    std::ifstream file(scriptPath, std::ios::binary);
    if (!file) throw std::runtime_error("could not read input script");
    const std::string script(std::istreambuf_iterator<char>(file), {});
    const std::string name(backendName);
    const forevertas::PhysicsBackend backend = name == "reference"
            ? forevertas::PhysicsBackend::Reference
            : name == "optimized"
            ? forevertas::PhysicsBackend::OptimizedCpu
            : forevertas::PhysicsBackend::Cuda;
    const SearchResult result = RunMismatchMutation(
            packs, scenario, script, backend, iterations);
    std::cout << name << " winner="
              << (result.winnerSource ==
                                  forevertas::SearchWinnerSource::Mutation
                          ? "mutation" : "baseline")
              << " iteration="
              << (result.winningIterationIndex
                          ? std::to_string(*result.winningIterationIndex)
                          : "none")
              << " score=" << std::setprecision(17) << result.bestScore
              << "\n" << forevertas::FormatInputScript(result.bestInputs);
    return true;
}

bool DiagnoseMismatchMutation(const char *packs,
                              const char *scenario,
                              const char *scriptPath) {
    std::ifstream file(scriptPath, std::ios::binary);
    if (!file) throw std::runtime_error("could not read input script");
    const std::string script(std::istreambuf_iterator<char>(file), {});
    const std::array<std::pair<const char *, SearchResult>, 3> results{{
            {"reference", RunMismatchMutation(packs, scenario, script,
                    forevertas::PhysicsBackend::Reference)},
            {"optimized", RunMismatchMutation(packs, scenario, script,
                    forevertas::PhysicsBackend::OptimizedCpu)},
            {"cuda", RunMismatchMutation(packs, scenario, script,
                    forevertas::PhysicsBackend::Cuda)},
    }};
    bool okay = true;
    const std::string expected = forevertas::FormatInputScript(
            results.front().second.bestInputs);
    for (const auto &[name, result] : results) {
        const std::string formatted =
                forevertas::FormatInputScript(result.bestInputs);
        std::cout << name << " winner="
                  << (result.winnerSource ==
                                      forevertas::SearchWinnerSource::Mutation
                              ? "mutation" : "baseline")
                  << " score=" << std::setprecision(17) << result.bestScore
                  << " finish="
                  << (result.bestTimeline.empty() ||
                              !result.bestTimeline.back().finishTimeMs
                              ? "none"
                              : std::to_string(*result.bestTimeline.back()
                                                       .finishTimeMs))
                  << " same_inputs=" << (formatted == expected) << "\n";
        if (formatted != expected ||
            result.bestScore != results.front().second.bestScore) {
            okay = false;
            std::cerr << name << " inputs:\n" << formatted;
        }
    }
    return okay;
}

// The replay's own inputs on the reference and on CUDA, tick by tick: the
// first diverging tick, or the CUDA failure with its diagnostic.
bool TraceReplay(const char *packs, const char *replay,
                 std::uint32_t horizonMs) {
    const SearchResult base = Run(
            packs, replay, forevertas::PhysicsBackend::OptimizedCpu, 1u, 0u,
            {DefaultModifier(forevertas::kRandomSteeringModifierId)},
            DefaultEvaluator(forevertas::kVelocityEvaluationId));
    // FTAS_TRACE_STORE=directory: the reference frames are kept there and
    // read back by later traces of the same replay and horizon
    std::vector<RawFrame> reference;
    std::string stored;
    if (const char *store = std::getenv("FTAS_TRACE_STORE")) {
        std::string name = replay;
        name = name.substr(name.find_last_of('/') + 1u);
        stored = std::string(store) + "/" + name + "." +
                std::to_string(horizonMs) + ".frames";
        std::ifstream file(stored, std::ios::binary);
        RawFrame frame;
        std::uint32_t finish = 0u;
        std::uint8_t flags = 0u;
        while (file.read(reinterpret_cast<char *>(&frame.timeMs),
                         sizeof frame.timeMs) &&
               file.read(reinterpret_cast<char *>(&frame.x), sizeof frame.x) &&
               file.read(reinterpret_cast<char *>(&frame.y), sizeof frame.y) &&
               file.read(reinterpret_cast<char *>(&frame.z), sizeof frame.z) &&
               file.read(reinterpret_cast<char *>(&finish), sizeof finish) &&
               file.read(reinterpret_cast<char *>(&flags), sizeof flags)) {
            frame.completed = (flags & 1u) != 0u;
            frame.finishTimeMs = (flags & 2u) != 0u
                    ? std::optional<std::uint32_t>(finish)
                    : std::nullopt;
            reference.push_back(frame);
        }
    }
    if (reference.empty()) {
        reference = SimulateFixedScript(
                packs, replay, base.bestInputs,
                forevertas::PhysicsBackend::Reference, horizonMs);
        if (!stored.empty()) {
            std::ofstream file(stored, std::ios::binary | std::ios::trunc);
            for (const RawFrame &frame : reference) {
                const std::uint32_t finish = frame.finishTimeMs.value_or(0u);
                const std::uint8_t flags = static_cast<std::uint8_t>(
                        (frame.completed ? 1u : 0u) |
                        (frame.finishTimeMs ? 2u : 0u));
                file.write(reinterpret_cast<const char *>(&frame.timeMs),
                           sizeof frame.timeMs);
                file.write(reinterpret_cast<const char *>(&frame.x),
                           sizeof frame.x);
                file.write(reinterpret_cast<const char *>(&frame.y),
                           sizeof frame.y);
                file.write(reinterpret_cast<const char *>(&frame.z),
                           sizeof frame.z);
                file.write(reinterpret_cast<const char *>(&finish),
                           sizeof finish);
                file.write(reinterpret_cast<const char *>(&flags),
                           sizeof flags);
            }
        }
    }
    std::vector<RawFrame> cuda;
    try {
        cuda = SimulateFixedScript(packs, replay, base.bestInputs,
                                   forevertas::PhysicsBackend::Cuda,
                                   horizonMs);
    } catch (const std::exception &error) {
        std::cout << "TRACE " << replay << " cuda error: " << error.what()
                  << std::endl;
        return false;
    }
    const std::size_t common = std::min(reference.size(), cuda.size());
    for (std::size_t index = 0u; index < common; ++index) {
        const RawFrame &left = reference[index];
        const RawFrame &right = cuda[index];
        if (left.x != right.x || left.y != right.y || left.z != right.z ||
            left.completed != right.completed ||
            left.finishTimeMs != right.finishTimeMs) {
            std::cout << std::setprecision(9) << "TRACE " << replay
                      << " diverges at " << left.timeMs << " ms: reference "
                      << left.x << "," << left.y << "," << left.z
                      << " cuda " << right.x << "," << right.y << ","
                      << right.z << std::endl;
            return false;
        }
    }
    std::cout << "TRACE " << replay << " equal for " << common
              << " ticks (reference " << reference.size() << ", cuda "
              << cuda.size() << ")" << std::endl;
    return reference.size() == cuda.size();
}

// Short searches per replay, CUDA against the reference: every modifier at
// one moment, random steering (also under a condition) and existing events
// over the second before it, half of the GPU targets there (the other half
// on the next shard), and a precise finish at the run's end.
// FTAS_SAMPLE_MS moves the evaluated moment (default 5000).
bool CheckEnvironmentSample(const char *packs, const char *replay,
                            std::uint32_t shard) {
    const auto started = std::chrono::steady_clock::now();
    const long sampleMs = std::getenv("FTAS_SAMPLE_MS") != nullptr
            ? std::max(1500L, std::atol(std::getenv("FTAS_SAMPLE_MS")))
            : 5000L;
    std::cout << "sample " << replay << std::endl;
    OptionConfiguration velocity =
            DefaultEvaluator(forevertas::kVelocityEvaluationId);
    velocity.settings["minTimeMs"] = std::to_string(sampleMs + 10);
    velocity.settings["maxTimeMs"] = std::to_string(sampleMs + 10);
    std::vector<OptionConfiguration> everyModifier;
    for (const auto &registration : forevertas::ModifierRegistry()) {
        OptionConfiguration modifier{registration.id,
                                     registration.defaultSettings};
        modifier.settings["minTimeMs"] = std::to_string(sampleMs);
        modifier.settings["maxTimeMs"] = std::to_string(sampleMs);
        everyModifier.push_back(std::move(modifier));
    }
    bool okay = CheckParity(packs, replay, "every modifier", 2u, 3u,
                            everyModifier, velocity, false, nullptr,
                            sampleMs + 20);
    OptionConfiguration random =
            DefaultModifier(forevertas::kRandomSteeringModifierId);
    random.settings["minTimeMs"] = std::to_string(sampleMs - 1000);
    random.settings["maxTimeMs"] = std::to_string(sampleMs);
    okay &= CheckParity(packs, replay, "random steering", 32u, 64u,
                        {random}, velocity, false, nullptr,
                        sampleMs + 20);
    okay &= CheckParity(packs, replay, "condition", 32u, 32u, {random},
                        velocity, false, nullptr, sampleMs + 20,
                        "car.localvel.x > 0");
    OptionConfiguration existing = DefaultModifier(
            forevertas::kExistingEventPerturbationModifierId);
    existing.settings["minTimeMs"] = std::to_string(sampleMs - 1000);
    existing.settings["maxTimeMs"] = std::to_string(sampleMs);
    okay &= CheckParity(packs, replay, "existing events", 32u, 64u,
                        {existing}, velocity, false, nullptr,
                        sampleMs + 20);
    std::uint32_t targetIndex = 0u;
    for (const auto &registration :
         forevertas::EvaluationTargetRegistry()) {
        if (registration.id == forevertas::kCustomVolumeEntryEvaluationId ||
            registration.id == forevertas::kCheckpointTimeEvaluationId ||
            registration.id ==
                    forevertas::kPreciseFinishTimeEvaluationId) {
            continue;
        }
        OptionConfiguration configured{registration.id,
                                       registration.defaultSettings};
        const auto minimum = configured.settings.find("minTimeMs");
        const auto maximum = configured.settings.find("maxTimeMs");
        if (minimum != configured.settings.end() &&
            maximum != configured.settings.end()) {
            minimum->second = std::to_string(sampleMs + 10);
            maximum->second = std::to_string(sampleMs + 10);
        }
        if (registration.id == forevertas::kStuntPointsEvaluationId) {
            configured.settings["targetTimeMs"] =
                    std::to_string(sampleMs + 10);
        }
        if (registration.id == forevertas::kScriptedTargetEvaluationId) {
            configured.settings["script"] =
                    "max car.speed\nmin car.y\ntarget 0 car.x";
        }
        if (registration.id == forevertas::kVolumeEntryEvaluationId ||
            registration.id == forevertas::kGateEntryEvaluationId ||
            (targetIndex++ + shard) % 2u != 0u) {
            continue;
        }
        if (registration.id == forevertas::kDistanceTargetEvaluationId) {
            configured.settings["eventType"] = "finish";
            configured.settings["route"] = "around";
        }
        okay &= CheckParity(packs, replay, "evaluator " + registration.id,
                            2u, 2u, {random}, configured, false, nullptr,
                            sampleMs + 20);
    }
    // a precise finish search over the run's last second (FTAS_NO_FINISH=1
    // skips it)
    if (std::getenv("FTAS_NO_FINISH") == nullptr) {
        const OptionConfiguration finishEvaluator = DefaultEvaluator(
                forevertas::kPreciseFinishTimeEvaluationId);
        const SearchResult base = Run(
                packs, replay, forevertas::PhysicsBackend::OptimizedCpu, 1u,
                0u, {random}, finishEvaluator, false, nullptr, false,
                std::nullopt, nullptr, false, false, 300000u);
        if (!base.bestState.raceCompleted) {
            throw std::runtime_error("the replay's inputs do not finish");
        }
        const long finishMs =
                static_cast<long>(base.bestEvaluationTimeMs) / 10L * 10L;
        OptionConfiguration late = random;
        late.settings["minTimeMs"] = std::to_string(finishMs - 1200);
        late.settings["maxTimeMs"] = std::to_string(finishMs - 200);
        okay &= CheckParity(
                packs, replay, "precise finish", 16u, 16u, {late},
                finishEvaluator, false, nullptr, std::nullopt, {},
                static_cast<std::uint32_t>(finishMs + 3000));
    }
    std::cout << (okay ? "PASS " : "FAIL ") << replay << " seconds="
              << std::chrono::duration<double>(
                         std::chrono::steady_clock::now() - started)
                         .count()
              << std::endl;
    return okay;
}

}  // namespace

// A precise-finish GPU search (FTAS_HUNT_TARGET: another target) steering hard in [fromMs, toMs]: when the car
// meets the finish arch, a GPU winner the CPU does not confirm ends it with a
// parity error (what the CPU and the GPU got).
bool HuntFinishParity(const char *packs, const char *replay,
                      std::uint32_t fromMs, std::uint32_t toMs,
                      std::uint64_t iterations, std::uint32_t seed) {
    OptionConfiguration steering =
            DefaultModifier(forevertas::kRandomSteeringModifierId);
    steering.settings["minTimeMs"] = std::to_string(fromMs);
    steering.settings["maxTimeMs"] = std::to_string(toMs);
    steering.settings["seed"] = std::to_string(seed);
    // FTAS_HUNT_MODIFIERS: more passes (ids, comma-separated; their window as the steering's)
    std::vector<OptionConfiguration> passes{steering};
    if (const char *more = std::getenv("FTAS_HUNT_MODIFIERS")) {
        std::stringstream list(more);
        for (std::string id; std::getline(list, id, ',');) {
            OptionConfiguration pass = DefaultModifier(id);
            if (pass.settings.count("minTimeMs") != 0u) pass.settings["minTimeMs"] = std::to_string(fromMs);
            if (pass.settings.count("maxTimeMs") != 0u) pass.settings["maxTimeMs"] = std::to_string(toMs);
            if (pass.settings.count("seed") != 0u) pass.settings["seed"] = std::to_string(seed + 17u);
            passes.push_back(pass);
        }
    }
    OptionConfiguration target = DefaultEvaluator(
            std::getenv("FTAS_HUNT_TARGET") != nullptr
                    ? std::getenv("FTAS_HUNT_TARGET")
                    : forevertas::kPreciseFinishTimeEvaluationId);
    if (target.id == forevertas::kDistanceTargetEvaluationId) {
        target.settings["eventType"] = "finish";
        target.settings["minTimeMs"] = std::to_string(fromMs);
        target.settings["maxTimeMs"] = std::to_string(toMs + 2000u);
    }
    // FTAS_HUNT_SCRIPT: the base inputs (an input script), else the replay's
    std::vector<forevertas::ParsedInputCommand> base;
    if (const char *path = std::getenv("FTAS_HUNT_SCRIPT")) {
        std::ifstream file(path, std::ios::binary);
        const forevertas::InputScriptParseResult parsed = forevertas::ParseInputScript(
                std::string(std::istreambuf_iterator<char>(file), {}));
        if (!parsed) throw std::runtime_error(*parsed.error);
        base = parsed.commands;
    }
    try {
        // FTAS_HUNT_BACKEND=hip: on an AMD GPU
        const forevertas::PhysicsBackend backend =
                std::getenv("FTAS_HUNT_BACKEND") != nullptr &&
                                std::string(std::getenv("FTAS_HUNT_BACKEND")) == "hip"
                        ? forevertas::PhysicsBackend::Hip
                        : forevertas::PhysicsBackend::Cuda;
        const SearchResult result = Run(
                packs, replay, backend, 4096u,
                iterations, passes, target,
                false, nullptr, false, std::nullopt, nullptr, false,
                std::getenv("FTAS_HUNT_PROMOTE") == nullptr ||
                        std::string(std::getenv("FTAS_HUNT_PROMOTE")) != "0",
                (toMs / 1000u + 8u) * 1000u, {}, nullptr,
                std::getenv("FTAS_HUNT_SCRIPT") != nullptr ? &base : nullptr);
        std::cout << "HUNT " << fromMs << "-" << toMs << " seed " << seed
                  << ": no disagreement, best " << std::setprecision(12)
                  << result.bestScore / 1e9 << " s after "
                  << result.iterations << " attempts" << std::endl;
        return true;
    } catch (const std::exception &error) {
        std::cout << "HUNT " << fromMs << "-" << toMs << " seed " << seed
                  << ": " << error.what() << std::endl;
        return std::string(error.what()).find("parity error") ==
                std::string::npos;
    }
}

int main(int argc, char **argv) {
    // --hunt-finish PACKS REPLAY FROM_MS TO_MS ITERATIONS [SEED]
    if ((argc == 7 || argc == 8) && std::string(argv[1]) == "--hunt-finish") {
        return HuntFinishParity(
                       argv[2], argv[3],
                       static_cast<std::uint32_t>(std::stoul(argv[4])),
                       static_cast<std::uint32_t>(std::stoul(argv[5])),
                       std::stoull(argv[6]),
                       argc == 8 ? static_cast<std::uint32_t>(std::stoul(argv[7])) : 1u)
                ? 0 : 1;
    }
    // --trace HORIZON_MS PACKS REPLAY...: the replay's inputs, reference
    // against CUDA tick by tick
    if (argc >= 5 && std::string(argv[1]) == "--trace") {
        bool okay = true;
        for (int index = 4; index < argc; ++index) {
            try {
                okay &= TraceReplay(
                        argv[3], argv[index],
                        static_cast<std::uint32_t>(std::stoul(argv[2])));
            } catch (const std::exception &error) {
                std::cout << "TRACE " << argv[index] << " error: "
                          << error.what() << std::endl;
                okay = false;
            }
        }
        return okay ? 0 : 1;
    }
    // --env-sample PACKS REPLAY...: one short CUDA parity sample per replay;
    // FTAS_SHARD is the first replay's shard (which targets it checks)
    if (argc >= 4 && std::string(argv[1]) == "--env-sample") {
        bool okay = true;
        const std::uint32_t firstShard =
                std::getenv("FTAS_SHARD") != nullptr
                ? static_cast<std::uint32_t>(
                          std::strtoul(std::getenv("FTAS_SHARD"), nullptr, 10))
                : 0u;
        for (int index = 3; index < argc; ++index) {
            try {
                okay &= CheckEnvironmentSample(
                        argv[2], argv[index],
                        firstShard + static_cast<std::uint32_t>(index - 3));
            } catch (const std::exception &error) {
                std::cout << "FAIL " << argv[index] << ": " << error.what()
                          << std::endl;
                okay = false;
            }
        }
        return okay ? 0 : 1;
    }
    const bool scriptParity = argc == 6 &&
            std::string(argv[1]) == "--script-parity";
    const bool mutationParity = argc == 5 &&
            std::string(argv[1]) == "--mutation-parity";
    const bool mutationBackend = argc == 7 &&
            std::string(argv[1]) == "--mutation-backend";
    const bool calibrationOnly =
            argc == 4 &&
            std::string(argv[1]) == "--calibration-only";
    const bool distanceOnly =
            argc == 4 &&
            (std::string(argv[1]) == "--distance-around-walls" ||
             std::string(argv[1]) == "--distance-around-walls-finish");
    const bool preciseFinishOnly =
            argc == 4 &&
            std::string(argv[1]) == "--precise-finish-only";
    const bool gpuPoolOnly = argc == 4 && std::string(argv[1]) == "--gpu-pool";
    // --slices PACKS REPLAY [CASE]: sliced GPU launches give the whole launches' results
    if ((argc == 4 || argc == 5) && std::string(argv[1]) == "--slices") {
        try {
            return CheckSlicedLaunches(argv[2], argv[3],
                                       argc == 5 ? std::optional<std::size_t>(std::stoul(argv[4]))
                                                 : std::nullopt)
                    ? 0 : 1;
        } catch (const std::exception &error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 4 && std::string(argv[1]) == "--condition-windows") {
        try {
            return CheckConditionWindowsParity(argv[2], argv[3]) ? 0 : 1;
        } catch (const std::exception &error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    // --previous-values PACKS REPLAY [CASE]
    if ((argc == 4 || argc == 5) && std::string(argv[1]) == "--previous-values") {
        try {
            return CheckPreviousValuesParity(argv[2], argv[3],
                                             argc == 5 ? std::optional<std::size_t>(std::stoul(argv[4]))
                                                       : std::nullopt)
                    ? 0 : 1;
        } catch (const std::exception &error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 4 && std::string(argv[1]) == "--wheel-geometry") {
        try {
            return CheckWheelGeometryParity(argv[2], argv[3]) ? 0 : 1;
        } catch (const std::exception &error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 4 && std::string(argv[1]) == "--local-velocity") {
        try {
            return CheckLocalVelocityConditionParity(argv[2], argv[3]) ? 0 : 1;
        } catch (const std::exception &error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    // --throughput [cpu-]exact|[cpu-]approximate SECONDS PACKS REPLAY (FTAS_PROMOTE=0: no promotion)
    if (argc == 6 && std::string(argv[1]) == "--throughput") {
        const std::string mode = argv[2];
        return MeasureThroughput(argv[4], argv[5], mode.find("approximate") != std::string::npos,
                                 mode.rfind("cpu-", 0) == 0, std::atof(argv[3])) ? 0 : 1;
    }
    const bool ordinaryParity =
            argc == 3 ||
            (argc == 4 && std::string_view(argv[1]).find("--") != 0u);
    if ((!scriptParity && !mutationParity && !mutationBackend &&
         !calibrationOnly && !distanceOnly &&
         !preciseFinishOnly && !gpuPoolOnly &&
         !ordinaryParity) ||
        ((calibrationOnly || preciseFinishOnly || distanceOnly || gpuPoolOnly) && argc != 4)) {
        std::cerr << "expected Packs directory and replay path\n";
        return 2;
    }
    const bool focusedMode = calibrationOnly || preciseFinishOnly || distanceOnly || gpuPoolOnly;
    const char *const packs = argv[focusedMode ? 2 : 1];
    const char *const replay = argv[focusedMode ? 3 : 2];
    try {
        if (scriptParity) {
            return DiagnoseFixedScript(
                    argv[2], argv[3], argv[4],
                    static_cast<std::uint32_t>(std::stoul(argv[5])))
                    ? 0 : 1;
        }
        if (mutationParity) {
            return DiagnoseMismatchMutation(argv[2], argv[3], argv[4])
                    ? 0 : 1;
        }
        if (mutationBackend) {
            return DiagnoseMutationBackend(
                    argv[2], argv[3], argv[4], argv[5],
                    std::stoull(argv[6])) ? 0 : 1;
        }
        if (calibrationOnly) {
            return CheckCalibration(packs, replay) ? 0 : 1;
        }
        if (distanceOnly) {
            return CheckDistanceAroundWallsParity(
                           packs, replay,
                           std::string(argv[1]) == "--distance-around-walls-finish"
                                   ? "finish" : "checkpoint")
                    ? 0 : 1;
        }
        if (preciseFinishOnly) {
            return CheckPreciseFinishParity(packs, replay) ? 0 : 1;
        }
        if (gpuPoolOnly) {
            OptionConfiguration velocity = DefaultEvaluator(forevertas::kVelocityEvaluationId);
            velocity.settings["minTimeMs"] = "2500";
            velocity.settings["maxTimeMs"] = "2500";
            OptionConfiguration custom = DefaultEvaluator(forevertas::kScriptedTargetEvaluationId);
            custom.settings["minTimeMs"] = "2500";
            custom.settings["maxTimeMs"] = "2500";
            custom.settings["script"] = "max car.speed";
            OptionConfiguration paretoCustom = custom;
            paretoCustom.settings["script"] = "max car.speed\nmin car.y";
            bool okay = CheckGpuPool(packs, replay, velocity, "speed");
            okay &= CheckGpuPool(packs, replay, custom, "custom target");
            okay &= CheckGpuPool(packs, replay, paretoCustom, "custom target, two objectives");
            return okay ? 0 : 1;
        }
        bool okay = CheckEquivalentDeletionPrefersFewerInputs(packs, replay);
        if (ordinaryParity && argc == 4) {
            okay &= CheckCheckpointConditionParity(packs, argv[3]);
        }
        okay &= CheckUnchangedIncumbentIsNotReconstructed(packs, replay);
        const OptionConfiguration velocity =
                DefaultEvaluator(forevertas::kVelocityEvaluationId);
        OptionConfiguration coverageVelocity = velocity;
        coverageVelocity.settings["minTimeMs"] = "1010";
        coverageVelocity.settings["maxTimeMs"] = "1010";
        constexpr std::int64_t shortEvaluationEndTimeMs = 1020;

        std::vector<OptionConfiguration> completeModifierPipeline;
        for (const auto &registration :
             forevertas::ModifierRegistry()) {
            OptionConfiguration modifier{
                    registration.id,
                    registration.defaultSettings};
            modifier.settings["minTimeMs"] = "1000";
            modifier.settings["maxTimeMs"] = "1000";
            completeModifierPipeline.push_back(std::move(modifier));
        }
        okay &= CheckParity(
                argv[1],
                argv[2],
                "complete modifier pipeline",
                2u,
                3u,
                completeModifierPipeline,
                coverageVelocity,
                false,
                nullptr,
                shortEvaluationEndTimeMs);

        const OptionConfiguration random = DefaultModifier(
                forevertas::kRandomSteeringModifierId);
        okay &= CheckParity(
                argv[1],
                argv[2],
                "condition excludes baseline by iteration count",
                4u,
                4u,
                {random},
                coverageVelocity,
                true,
                nullptr,
                shortEvaluationEndTimeMs,
                "iterations > 0");
        const SearchResult conditionReference = Run(
                argv[1], argv[2],
                forevertas::PhysicsBackend::Reference,
                1u, 4u, {random}, coverageVelocity,
                false, nullptr, false, shortEvaluationEndTimeMs,
                nullptr, false, false,
                forevertas::kDefaultSimulationHorizonMs,
                "iterations > 0");
        const SearchResult conditionOptimized = Run(
                argv[1], argv[2],
                forevertas::PhysicsBackend::OptimizedCpu,
                1u, 4u, {random}, coverageVelocity,
                false, nullptr, false, shortEvaluationEndTimeMs,
                nullptr, false, false,
                forevertas::kDefaultSimulationHorizonMs,
                "iterations > 0");
        okay &= SameAuthoritativeResult(
                conditionReference,
                conditionOptimized,
                "condition optimized CPU");
        const SearchResult baselineProbe = Run(
                packs,
                replay,
                forevertas::PhysicsBackend::Reference,
                1u,
                0u,
                {random},
                velocity,
                false,
                nullptr,
                true);
        if (baselineProbe.bestTimeline.size() < 3u) {
            throw std::runtime_error(
                    "baseline sampling did not produce a timeline");
        }
        const auto volumeTargetPosition = std::find_if(
                baselineProbe.bestTimeline.begin(),
                baselineProbe.bestTimeline.end(),
                [](const forevertas::SearchTimelineFrame &frame) {
                    return frame.timeMs == 1020;
                });
        if (volumeTargetPosition ==
            baselineProbe.bestTimeline.end()) {
            throw std::runtime_error(
                    "baseline sampling missed the short parity target");
        }
        const forevertas::SearchTimelineFrame &volumeTarget =
                *volumeTargetPosition;
        const auto decimal = [](float value) {
            std::ostringstream stream;
            stream << std::setprecision(17)
                   << static_cast<double>(value);
            return stream.str();
        };
        const forevertas::SearchTimelineFrame &steeringTarget =
                baselineProbe.bestTimeline[
                        std::min<std::size_t>(
                                500u,
                                baselineProbe.bestTimeline.size() - 1u)];
        const forevertas::SearchTimelineFrame &steeringPrevious =
                baselineProbe.bestTimeline[
                        std::min<std::size_t>(
                                499u,
                                baselineProbe.bestTimeline.size() - 1u)];
        const double tangentX =
                steeringTarget.positionX -
                steeringPrevious.positionX;
        const double tangentZ =
                steeringTarget.positionZ -
                steeringPrevious.positionZ;
        const double tangentLength =
                std::hypot(tangentX, tangentZ);
        const double lateralX = tangentLength == 0.0
                ? 20.0
                : -20.0 * tangentZ / tangentLength;
        const double lateralZ = tangentLength == 0.0
                ? 0.0
                : 20.0 * tangentX / tangentLength;
        OptionConfiguration offLinePoint = DefaultEvaluator(
                forevertas::kPointTargetEvaluationId);
        offLinePoint.settings["minTimeMs"] = "4000";
        offLinePoint.settings["maxTimeMs"] = "6000";
        offLinePoint.settings["x"] =
                decimal(static_cast<float>(
                        steeringTarget.positionX + lateralX));
        offLinePoint.settings["y"] =
                decimal(steeringTarget.positionY);
        offLinePoint.settings["z"] =
                decimal(static_cast<float>(
                        steeringTarget.positionZ + lateralZ));
        okay &= CheckParity(
                argv[1],
                argv[2],
                "random-steering winning candidate",
                32u,
                64u,
                {random},
                offLinePoint,
                false);
        okay &= CheckParity(
                argv[1],
                argv[2],
                "existing-event winning candidate",
                32u,
                64u,
                {DefaultModifier(
                        forevertas::
                                kExistingEventPerturbationModifierId)},
                offLinePoint,
                true);
        for (const auto &registration :
             forevertas::EvaluationTargetRegistry()) {
            if (registration.id ==
                        forevertas::kCustomVolumeEntryEvaluationId ||
                registration.id == forevertas::kCheckpointTimeEvaluationId ||
                registration.id ==
                        forevertas::kPreciseFinishTimeEvaluationId ||
                registration.id == forevertas::kGateEntryEvaluationId) {
                continue;
            }
            OptionConfiguration configured{
                    registration.id,
                    registration.defaultSettings};
            const auto minimum =
                    configured.settings.find("minTimeMs");
            const auto maximum =
                    configured.settings.find("maxTimeMs");
            if (minimum != configured.settings.end() &&
                maximum != configured.settings.end()) {
                minimum->second = "1010";
                maximum->second = "1010";
            }
            if (registration.id ==
                forevertas::kStuntPointsEvaluationId) {
                configured.settings["targetTimeMs"] = "1010";
            }
            if (registration.id ==
                forevertas::kDistanceTargetEvaluationId) {
                configured.settings["eventType"] = "finish";
            }
            if (registration.id ==
                forevertas::kScriptedTargetEvaluationId) {
                configured.settings["script"] =
                        "max car.speed\nmin car.y\ntarget 0 car.x";
            }
            if (registration.id ==
                forevertas::kVolumeEntryEvaluationId) {
                configured.settings["centerX"] =
                        decimal(volumeTarget.positionX);
                configured.settings["centerY"] =
                        decimal(volumeTarget.positionY);
                configured.settings["centerZ"] =
                        decimal(volumeTarget.positionZ);
                configured.settings["sizeX"] = "0.01";
                configured.settings["sizeY"] = "0.01";
                configured.settings["sizeZ"] = "0.01";
            }
            okay &= CheckParity(
                    argv[1],
                    argv[2],
                    "evaluator " + registration.id,
                    2u,
                    2u,
                    {random},
                    configured,
                    false,
                    nullptr,
                    registration.id ==
                                    forevertas::
                                            kPreciseFinishTimeEvaluationId
                            ? std::nullopt
                            : std::optional<std::int64_t>(
                                      shortEvaluationEndTimeMs));
        }

        double batchOneSeconds = 0.0;
        okay &= CheckParity(
                argv[1], argv[2], "batch size one",
                1u, 4u, {random}, velocity, false,
                &batchOneSeconds);
        const auto largeStarted = std::chrono::steady_clock::now();
        const SearchResult large = Run(
                argv[1],
                argv[2],
                forevertas::PhysicsBackend::Cuda,
                256u,
                257u,
                {random},
                velocity);
        const double largeSeconds =
                std::chrono::duration<double>(
                        std::chrono::steady_clock::now() -
                        largeStarted)
                        .count();
        const double batchOneRate =
                batchOneSeconds > 0.0
                ? 4.0 / batchOneSeconds
                : 0.0;
        const double largeRate =
                largeSeconds > 0.0
                ? static_cast<double>(large.iterations) /
                          largeSeconds
                : 0.0;
        if (large.iterations != 257u ||
            largeRate <= batchOneRate) {
            std::cerr << "large partial CUDA batch did not complete\n";
            okay = false;
        }
        std::cout << "stadium_cuda_batch_one_candidates_per_second="
                  << batchOneRate << '\n';
        std::cout << "realistic_stadium_cuda_candidates_per_second="
                  << largeRate
                  << '\n';

        OptionConfiguration shortInsertion = DefaultModifier(
                forevertas::kInputInsertionModifierId);
        shortInsertion.settings["minTimeMs"] = "1000";
        shortInsertion.settings["maxTimeMs"] = "1000";
        shortInsertion.settings["steerMinCount"] = "1";
        shortInsertion.settings["steerMaxCount"] = "1";
        shortInsertion.settings["steerMaxHoldMs"] = "0";
        shortInsertion.settings["steerOffsetMin"] = "0.1";
        shortInsertion.settings["steerOffsetMax"] = "0.1";
        OptionConfiguration shortVelocity = velocity;
        shortVelocity.settings["minTimeMs"] = "1010";
        shortVelocity.settings["maxTimeMs"] = "1010";
        const auto aboveOldCapStarted =
                std::chrono::steady_clock::now();
        const SearchResult aboveOldCap = Run(
                argv[1],
                argv[2],
                forevertas::PhysicsBackend::Cuda,
                8192u,
                8192u,
                {shortInsertion},
                shortVelocity);
        const double aboveOldCapSeconds =
                std::chrono::duration<double>(
                        std::chrono::steady_clock::now() -
                        aboveOldCapStarted)
                        .count();
        if (aboveOldCap.iterations != 8192u ||
            aboveOldCap.evaluatorCalls != 8193u) {
            std::cerr
                    << "CUDA did not fully evaluate a batch above the "
                       "old cap\n";
            okay = false;
        }
        std::cout << "cuda_8192_batch_candidates_per_second="
                  << 8192.0 / aboveOldCapSeconds << '\n';

        const SearchResult replayA = Run(
                argv[1], argv[2],
                forevertas::PhysicsBackend::Cuda,
                13u, 31u, {random}, velocity);
        const SearchResult replayB = Run(
                argv[1], argv[2],
                forevertas::PhysicsBackend::Cuda,
                13u, 31u, {random}, velocity);
        okay &= SameAuthoritativeResult(
                replayA, replayB, "deterministic CUDA replay");
        okay &= CheckCancellation(argv[1], argv[2]);
        return okay ? 0 : 1;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
