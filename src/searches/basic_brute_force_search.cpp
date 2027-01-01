#include "searches/window_clock_evidence.h"
#include "searches/basic_brute_force_search.h"
#include "searches/attempt_collections.h"
#include "searches/compute_turns.h"
#include "diagnostics/diagnostics_log.h"
#include "searches/gpu_segment_escalation.h"

#include "evaluators/distance_target_evaluator.h"
#include "evaluators/evaluator_utils.h"
#include "evaluators/pose_target_evaluator.h"
#include "evaluators/velocity_evaluator.h"
#include "mutations/input_event_formatter.h"
#include "mutations/input_event_utils.h"
#include "physics_backend.h"
#include "searches/cuda_batch_calibrator.h"
#include "searches/gpu_recovery.h"
#include "searches/search_runner.h"
#include "searches/segment_attempts.h"
#include "searches/known_attempts.h"
#include "searches/finish_times_sought.h"
#include "searches/missed_ticks.h"
#include "searches/unchanged_run.h"
#include "searches/cuda_calibration_safety.h"
#if FOREVERVALIDATOR_HAS_HIP
#include "searches/hip_calibration_limits.h"
#endif
#include "searches/option_settings_utils.h"
#include "searches/parity_score.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#if FOREVERVALIDATOR_HAS_CUDA
#include <cuda_runtime_api.h>
#endif

namespace forevertas {
namespace {

using forevervalidator::DiscriminatedResult;
using forevervalidator::Vector3;
using forevervalidator::experimental::PhysicsSandbox;
using forevervalidator::experimental::PhysicsSandboxCarState;
using forevervalidator::experimental::PhysicsSandboxInputEvent;
using forevervalidator::experimental::PhysicsSandboxInputAction;
using forevervalidator::experimental::PhysicsSandboxState;
using forevervalidator::experimental::PhysicsSandboxStateView;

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

bool SameVector(const Vector3 &left, const Vector3 &right) {
    return left.x == right.x && left.y == right.y && left.z == right.z;
}

bool SameCar(const PhysicsSandboxCarState &left,
             const PhysicsSandboxCarState &right) {
    return left.rotationX == right.rotationX &&
           left.rotationY == right.rotationY &&
           left.rotationZ == right.rotationZ &&
           left.rotationW == right.rotationW &&
           SameVector(left.position, right.position) &&
           SameVector(left.linearSpeed, right.linearSpeed) &&
           SameVector(left.angularSpeed, right.angularSpeed) &&
           SameVector(left.force, right.force) &&
           SameVector(left.torque, right.torque);
}

bool SameState(const PhysicsSandboxStateView &left,
               const PhysicsSandboxStateView &right) {
    return left.tick == right.tick && left.timeMs == right.timeMs &&
           left.mapEnvironment == right.mapEnvironment &&
           left.vehicleModel == right.vehicleModel &&
           left.playMode == right.playMode && SameCar(left.car, right.car) &&
           left.accelerate == right.accelerate &&
           left.brake == right.brake && left.steering == right.steering &&
           left.checkpointsCollected == right.checkpointsCollected &&
           left.checkpointsTotal == right.checkpointsTotal &&
           left.completedLaps == right.completedLaps &&
           left.totalLaps == right.totalLaps &&
           left.raceCompleted == right.raceCompleted &&
           left.raceGivenUp == right.raceGivenUp &&
           left.finishTimeMs == right.finishTimeMs &&
           left.finishTime == right.finishTime &&
           left.respawnCount == right.respawnCount &&
           left.stuntsScore == right.stuntsScore;
}

void CheckCancellation(const SearchRunControl *control) {
    if (control != nullptr && control->cancellationRequested &&
        control->cancellationRequested()) {
        throw SearchCancelled();
    }
}

void BeginIteration(const SearchRunControl *control) {
    CheckCancellation(control);
    if (control != nullptr && control->beginIteration &&
        !control->beginIteration()) {
        throw SearchCancelled();
    }
}

bool StopRequested(const SearchRunControl *control) {
    return control != nullptr && control->stopRequested &&
            control->stopRequested();
}

bool IterationLimitReached(const SearchRunControl *control,
                           std::uint64_t iterations) {
    return control != nullptr && control->iterationLimit &&
            iterations >= *control->iterationLimit;
}

void ReportProgress(const SearchRunControl *control,
                    SearchProgressStage stage,
                    std::uint64_t completedWork,
                    std::uint64_t totalWork = 0u) {
    if (control != nullptr && control->progressChanged) {
        control->progressChanged({stage, completedWork, totalWork});
    }
}

#if FOREVERVALIDATOR_HAS_CUDA || FOREVERVALIDATOR_HAS_HIP
void ReportCudaBatchSize(const SearchRunControl *control,
                         std::uint32_t batchSize) {
    if (control != nullptr && control->cudaBatchSizeChanged) {
        control->cudaBatchSizeChanged(batchSize);
    }
}

bool CudaBatchProfilingEnabled() {
    static const bool enabled = []() {
#if defined(_WIN32)
        char *value = nullptr;
        std::size_t valueSize = 0u;
        if (_dupenv_s(&value, &valueSize,
                      "FOREVERTAS_CUDA_PROFILE") != 0) {
            return false;
        }
        const bool result = value != nullptr && value[0] != '\0' &&
                !(value[0] == '0' && value[1] == '\0');
        std::free(value);
        return result;
#else
        const char *value = std::getenv("FOREVERTAS_CUDA_PROFILE");
        return value != nullptr && value[0] != '\0' &&
                !(value[0] == '0' && value[1] == '\0');
#endif
    }();
    return enabled;
}

// The log gets a search's first GPU batches, then one every 30 s.
thread_local std::uint32_t loggedGpuBatches = 0u;
thread_local double loggedLongestLaunch = 0.0;
thread_local std::chrono::steady_clock::time_point lastLoggedGpuBatch{};

void ReportCudaBatchProfile(
        const char *phase,
        const forevervalidator::experimental::
                PhysicsSandboxCudaSearchBatch &batch,
        std::uint64_t timelineTickCount,
        std::chrono::steady_clock::duration wallElapsed) {
    const auto now = std::chrono::steady_clock::now();
    if (diagnostics::LogOpen() &&
        (loggedGpuBatches < 4u || now - lastLoggedGpuBatch >= std::chrono::seconds(30))) {
        ++loggedGpuBatches;
        lastLoggedGpuBatch = now;
        diagnostics::Log("gpu batch (%s) at candidate %llu: %u candidates, %.1f ms (kernels %.1f ms, "
                         "%u launches, the longest %.1f ms: %s), %.0f MiB on the device%s%s",
                         phase, static_cast<unsigned long long>(batch.firstCandidateId),
                         batch.candidateCount,
                         std::chrono::duration<double, std::milli>(wallElapsed).count(),
                         batch.metrics.kernelMilliseconds,
                         batch.metrics.simulationLaunches,
                         batch.metrics.longestLaunchMilliseconds, batch.metrics.longestLaunch.c_str(),
                         static_cast<double>(batch.metrics.residentDeviceBytes) / (1024.0 * 1024.0),
                         batch.bestChanged ? ", new best" : "", batch.cancelled ? ", cancelled" : "");
    }
    // (every one that is the longest so far and well over a slice's 30 ms: that is seldom, and the line above comes twice a minute)
    if (diagnostics::LogOpen() && batch.metrics.longestLaunchMilliseconds > std::max(45.0, 1.2 * loggedLongestLaunch)) {
        loggedLongestLaunch = batch.metrics.longestLaunchMilliseconds;
        diagnostics::Log("gpu: a launch took %.1f ms: %s", loggedLongestLaunch, batch.metrics.longestLaunch.c_str());
    }
    if (!CudaBatchProfilingEnabled()) {
        return;
    }
    const double wallMilliseconds =
            std::chrono::duration<double, std::milli>(
                    wallElapsed)
                    .count();
    const double attemptsPerSecond =
            wallMilliseconds > 0.0
            ? static_cast<double>(batch.candidateCount) *
                      1000.0 / wallMilliseconds
            : 0.0;
    const double simulatedTicks =
            static_cast<double>(batch.evaluatedCandidateCount) *
            static_cast<double>(timelineTickCount);
    const double physicsTicksPerSecond =
            batch.metrics.simulationKernelMilliseconds > 0.0
            ? simulatedTicks * 1000.0 /
                      batch.metrics.simulationKernelMilliseconds
            : 0.0;
    std::clog << "forevertas_cuda_batch"
              << " phase=" << phase
              << " first_candidate=" << batch.firstCandidateId
              << " candidates=" << batch.candidateCount
              << " active=" << batch.evaluatedCandidateCount
              << " timeline_ticks=" << timelineTickCount
              << " attempts_per_second=" << attemptsPerSecond
              << " physics_ticks_per_second="
              << physicsTicksPerSecond
              << " wall_ms=" << wallMilliseconds
              << " kernel_ms=" << batch.metrics.kernelMilliseconds
              << " mutation_ms="
              << batch.metrics.mutationKernelMilliseconds
              << " simulation_ms="
              << batch.metrics.simulationKernelMilliseconds
              << " simulation_launches=" << batch.metrics.simulationLaunches
              << " longest_launch_ms=" << batch.metrics.longestLaunchMilliseconds
              << " longest_launch=\"" << batch.metrics.longestLaunch << '"'
              << " finish_refinement_ms="
              << batch.metrics.finishRefinementKernelMilliseconds
              << " winner_capture_ms="
              << batch.metrics.winnerStateCaptureKernelMilliseconds
              << " finalization_ms="
              << batch.metrics.finalizationKernelMilliseconds
              << " best_changed=" << batch.bestChanged
              << " resident_mib="
              << static_cast<double>(
                         batch.metrics.residentDeviceBytes) /
                         (1024.0 * 1024.0)
              << '\n'
              << std::flush;
}

CudaCalibrationDeviceLimits QueryGpuCalibrationDeviceLimits(
        forevervalidator::SimulationBackend backend) {
#if FOREVERVALIDATOR_HAS_HIP
    if (backend == forevervalidator::SimulationBackend::Hip) {
        return QueryHipCalibrationDeviceLimits();
    }
#endif
#if FOREVERVALIDATOR_HAS_CUDA
    if (backend == forevervalidator::SimulationBackend::Cuda) {
        int device = 0;
        cudaDeviceProp properties{};
        std::size_t freeMemory = 0u;
        std::size_t totalMemory = 0u;
        cudaError_t error = cudaGetDevice(&device);
        if (error == cudaSuccess) {
            error = cudaGetDeviceProperties(&properties, device);
        }
        if (error == cudaSuccess) {
            error = cudaMemGetInfo(&freeMemory, &totalMemory);
        }
        if (error != cudaSuccess) {
            throw std::runtime_error(
                    std::string("querying CUDA calibration safety limits "
                                "failed: ") +
                    cudaGetErrorString(error));
        }

        CudaCalibrationDeviceLimits limits;
        limits.totalMemoryBytes = totalMemory;
        limits.freeMemoryBytes = freeMemory;
        limits.maximumThreadsPerBlock =
                static_cast<std::uint32_t>(
                        properties.maxThreadsPerBlock);
        limits.maximumGridDimensionX =
                static_cast<std::uint32_t>(
                        properties.maxGridSize[0]);
        limits.registersPerBlock =
                static_cast<std::uint32_t>(
                        properties.regsPerBlock);
        limits.registersPerMultiprocessor =
                static_cast<std::uint32_t>(
                        properties.regsPerMultiprocessor);
        limits.maximumThreadsPerMultiprocessor =
                static_cast<std::uint32_t>(
                        properties.maxThreadsPerMultiProcessor);
        limits.maximumBlocksPerMultiprocessor =
                static_cast<std::uint32_t>(
                        properties.maxBlocksPerMultiProcessor);
        limits.multiprocessorCount =
                static_cast<std::uint32_t>(
                        properties.multiProcessorCount);
        // (an attribute: CUDA 13 has it no longer in cudaDeviceProp)
        int watchdog = 0;
        if (cudaDeviceGetAttribute(&watchdog, cudaDevAttrKernelExecTimeout, device) != cudaSuccess) watchdog = 0;
        limits.kernelWatchdog = watchdog != 0;
        return limits;
    }
#endif
    throw std::runtime_error("selected GPU backend is not compiled");
}

CudaCalibrationBatchProfile CudaCalibrationProfile(
        const forevervalidator::experimental::
                PhysicsSandboxCudaSearchBatch &batch,
        std::uint32_t batchCapacity) {
    CudaCalibrationBatchProfile profile;
    profile.batchSize = std::max(batch.candidateCount, 1u);
    profile.batchCapacity = batchCapacity;
    profile.residentDeviceBytes =
            batch.metrics.residentDeviceBytes;
    profile.reservationBytesPerCandidate = batch.metrics.reservationBytesPerCandidate;
    profile.bytesPerCandidate = batch.metrics.bytesPerCandidate;
    profile.bytesPerLane = batch.metrics.bytesPerLane;
    profile.sessionBytes = batch.metrics.sessionBytes;
    profile.lanes = batch.metrics.lanes;
    profile.mostLanes = batch.metrics.mostLanes;
    // the longest GPU launch (FV runs the timelines in slices, launches of
    // about kLaunchMilliseconds)
    profile.kernelMilliseconds = batch.metrics.longestLaunchMilliseconds;
    profile.simulationThreadsPerBlock =
            batch.metrics.simulationThreadsPerBlock;
    profile.simulationRegistersPerThread =
            batch.metrics.simulationRegistersPerThread;
    profile.simulationLocalBytesPerThread =
            batch.metrics.simulationLocalBytesPerThread;
    profile.simulationActiveBlocksPerMultiprocessor =
            batch.metrics
                    .simulationActiveBlocksPerMultiprocessor;
    profile.simulationTheoreticalOccupancy =
            batch.metrics.simulationTheoreticalOccupancy;
    return profile;
}

void ReportRejectedCudaCalibrationBatch(
        std::uint32_t batchSize,
        const CudaCalibrationSafetyDecision &decision) {
    diagnostics::Log("gpu calibration: %u candidates refused: %s", batchSize, decision.reason.c_str());
    std::clog << "forevertas_cuda_calibration_rejected"
              << " candidates=" << batchSize
              << " reason=\"" << decision.reason << '"'
              << " transient_mib="
              << static_cast<double>(
                         decision.requiredTransientBytes) /
                         (1024.0 * 1024.0)
              << " reserved_headroom_mib="
              << static_cast<double>(
                         decision.reservedMemoryHeadroomBytes) /
                         (1024.0 * 1024.0)
              << " predicted_kernel_ms="
              << decision.predictedKernelMilliseconds
              << '\n'
              << std::flush;
}

void ReportCudaCalibrationSelection(
        const CudaBatchCalibrator &calibrator) {
    diagnostics::Log("gpu calibration: %u candidates%s, %.0f per second, %.1f s measuring",
                     calibrator.CurrentBatchSize(), calibrator.Confirming() ? " (confirming)" : "",
                     calibrator.BestThroughput(), calibrator.SpentSeconds());
    std::clog << "forevertas_cuda_calibration_selected"
              << " candidates="
              << calibrator.CurrentBatchSize()
              << (calibrator.Confirming() ? " confirming=1" : "")
              << " sustained_iterations_per_second="
              << calibrator.BestThroughput()
              << " measured_sizes="
              << calibrator.ReliableMeasurementCount()
              << " calibration_seconds="
              << calibrator.SpentSeconds()
              << '\n'
              << std::flush;
}
#endif

std::uint64_t TickCount(std::uint64_t durationMs,
                        std::uint32_t tickDurationMs) {
    if (durationMs % tickDurationMs != 0u) {
        throw std::runtime_error(
                "sandbox state time is not aligned to the tick duration");
    }
    return durationMs / tickDurationMs;
}

PhysicsSandboxStateView AdvanceTo(PhysicsSandbox &sandbox,
                                  std::uint64_t currentTimeMs,
                                  std::uint64_t targetTimeMs,
                                  std::uint32_t tickDurationMs,
                                  const SearchRunControl *control) {
    if (currentTimeMs > targetTimeMs) {
        throw std::runtime_error("sandbox is already past the requested time");
    }
    if (currentTimeMs == targetTimeMs) {
        return Require(sandbox.ReadState(), "reading sandbox state");
    }

    constexpr std::uint32_t maxTicksPerAdvance = 128u;
    std::uint64_t ticksRemaining =
            TickCount(targetTimeMs - currentTimeMs, tickDurationMs);
    PhysicsSandboxStateView state;
    while (ticksRemaining != 0u) {
        CheckCancellation(control);
        const std::uint32_t ticks =
                static_cast<std::uint32_t>(
                        std::min<std::uint64_t>(ticksRemaining,
                                                maxTicksPerAdvance));
        state = Require(sandbox.AdvanceTicks(ticks), "advancing sandbox");
        ticksRemaining -= ticks;
    }
    CheckCancellation(control);
    return state;
}

// AdvanceTo a tick at a time, following the conditions' windowed rules
// (always/once) on the way; `previous` is the tick before `currentTimeMs`'s.
PhysicsSandboxStateView AdvanceWatching(PhysicsSandbox &sandbox,
                                        PhysicsSandboxStateView previous,
                                        std::uint64_t targetTimeMs,
                                        const SearchRunControl *control,
                                        const ConditionProgram &condition,
                                        ConditionWindowState &windows,
                                        const std::function<ConditionExecutionContext(std::uint32_t)> &atTick = {}) {
    while (previous.timeMs < targetTimeMs) {
        CheckCancellation(control);
        const PhysicsSandboxStateView state = Require(sandbox.AdvanceTicks(1u), "advancing sandbox");
        if (state.raceGivenUp) return state;  // this tick and all later ones count for nothing
        condition.Tick(previous, state, atTick ? atTick(state.timeMs) : ConditionExecutionContext{}, windows);
        if (atTick && (windows.failed || state.raceCompleted)) return state;
        previous = state;
    }
    return previous;
}

// Ticks that run back to back before somebody looks at them.
constexpr std::uint64_t kTicksAtOnce = 64u;

struct BestIteration {
    std::shared_ptr<const WindowClockEvidence> clock;
    std::optional<EvaluationSample> evaluation;
    SearchWinnerSource source = SearchWinnerSource::Baseline;
    std::optional<std::uint64_t> iterationIndex;
    std::size_t mutationCount = 0u;
    std::uint32_t evaluationTick = 0u;
    double detail0 = 0.0;
    double detail1 = 0.0;
    PhysicsSandboxStateView view;
    std::optional<PhysicsSandboxState> snapshot;
    std::vector<PhysicsSandboxInputEvent> inputs;
};

void ReportLive(
        const SearchRunControl *control,
        const BestIteration &best,
        std::uint64_t iterations,
        std::uint64_t evaluatorCalls,
        std::uint64_t mutationImprovementCount,
        std::uint64_t totalMutationCount,
        std::chrono::steady_clock::duration elapsed,
        const std::optional<std::chrono::steady_clock::duration>
                &lastImprovementElapsed) {
    if (control == nullptr) {
        return;
    }
    if (control->statisticsChanged) {
        control->statisticsChanged({iterations, elapsed});
    }
    if (!control->liveChanged || !best.evaluation) {
        return;
    }
    control->liveChanged({
            best.source,
            best.iterationIndex,
            best.mutationCount,
            best.evaluation->score,
            best.evaluation->timeMs,
            best.evaluation->description,
            best.view,
            best.inputs,
            iterations,
            evaluatorCalls,
            mutationImprovementCount,
            totalMutationCount,
            elapsed,
            lastImprovementElapsed,
            {},
            best.evaluation->objectiveScores,
            best.evaluation->metricValues});
}

#if FOREVERVALIDATOR_HAS_CUDA || FOREVERVALIDATOR_HAS_HIP
std::string CudaEvaluationDescription(
        const forevervalidator::experimental::
                PhysicsSandboxCudaEvaluator &evaluator,
        const forevervalidator::experimental::
                PhysicsSandboxCudaSearchBatch &batch) {
    using namespace forevervalidator::experimental;
    return std::visit(
            [&](const auto &configured) -> std::string {
                using T = std::decay_t<decltype(configured)>;
                if constexpr (std::is_same_v<
                                      T,
                                      PhysicsSandboxCudaVelocityEvaluator>) {
                    return MetricDescription(
                            configured.holdTicks > 1u
                                    ? (configured.projected ? "Sustained projected velocity"
                                                            : "Sustained velocity")
                                    : (configured.projected ? "Projected velocity" : "Velocity"),
                            batch.bestScore,
                            "m/s",
                            batch.bestTimeMs);
                } else if constexpr (std::is_same_v<
                                             T,
                                             PhysicsSandboxCudaPointEvaluator>) {
                    return MetricDescription(
                            "Point distance",
                            batch.bestScore,
                            "m",
                            batch.bestTimeMs);
                } else if constexpr (std::is_same_v<
                                             T,
                                             PhysicsSandboxCudaPoseEvaluator>) {
                    if (configured.secondaryMode != pose_secondary::Mode::Off) {
                        const double error = batch.bestScore >= 0.0 ? batch.bestScore
                                : (1.0 - configured.rotationWeight) * batch.bestDetail0 +
                                      configured.rotationWeight * batch.bestDetail1;
                        return DescribePoseEvaluation(batch.bestScore, error, batch.bestDetail0,
                                                      batch.bestDetail1, batch.bestTimeMs,
                                                      configured.secondaryMode);
                    }
                    constexpr double radiansToDegrees =
                            180.0 / 3.14159265358979323846;
                    std::ostringstream description;
                    description.precision(8);
                    description
                            << "Pose error: " << batch.bestScore
                            << " (position " << batch.bestDetail0
                            << " m, rotation "
                            << batch.bestDetail1 * radiansToDegrees
                            << " deg) at "
                            << FormatRaceTimeMilliseconds(
                                       batch.bestTimeMs);
                    return description.str();
                } else if constexpr (std::is_same_v<
                                             T,
                                             PhysicsSandboxCudaVolumeEntryEvaluator>) {
                    if (configured.entrySpeed) {
                        return MetricDescription("Volume entry speed",
                                                 batch.bestScore, "m/s",
                                                 batch.bestTimeMs);
                    }
                    return TimeMetricDescription(
                            "Volume entry time", batch.bestTimeMs);
                } else if constexpr (std::is_same_v<
                                             T,
                                             PhysicsSandboxCudaCustomVolumeEntryEvaluator>) {
                    if (configured.entrySpeed) {
                        return MetricDescription("Custom volume entry speed",
                                                 batch.bestScore, "m/s",
                                                 batch.bestTimeMs);
                    }
                    return TimeMetricDescription(
                            "Custom volume entry time", batch.bestTimeMs);
                } else if constexpr (std::is_same_v<
                                             T,
                                             PhysicsSandboxCudaDistanceEvaluator>) {
                    std::string target = configured.finish
                            ? std::string("the finish")
                            : "checkpoint " +
                                      std::to_string(std::uint64_t{configured.checkpointIndex} + 1u);
                    target += " of lap " + std::to_string(configured.lap);
                    if (batch.bestScore < 5e11) {
                        return "Reached " + target + " at " +
                               FormatRaceTimeMilliseconds(batch.bestTimeMs);
                    }
                    const DistanceTargetMiss miss = DistanceTargetMissOf(batch.bestScore).value_or(DistanceTargetMiss{});
                    return MetricDescription(
                            ((configured.aroundWalls.empty() ? "Distance to " : "Distance around walls to ") + target +
                             CheckpointsBeforeText(miss.before)).c_str(),
                            miss.metres, "m", batch.bestTimeMs);
                } else if constexpr (std::is_same_v<
                                             T,
                                             PhysicsSandboxCudaCheckpointEvaluator>) {
                    return TimeMetricDescription(
                            configured.finish ? "Finish checkpoint time" : "Checkpoint time",
                            batch.bestTimeMs);
                } else if constexpr (std::is_same_v<
                                             T,
                                             PhysicsSandboxCudaStuntPointsEvaluator>) {
                    return "Stunt points: " +
                            std::to_string(
                                    static_cast<std::uint32_t>(
                                            batch.bestScore)) +
                            " at " +
                            FormatRaceTimeMilliseconds(
                                    batch.bestTimeMs);
                } else if constexpr (std::is_same_v<
                                             T,
                                             PhysicsSandboxCudaScriptedEvaluator>) {
                    std::ostringstream description;
                    description.precision(8);
                    for (std::size_t i = 0u;
                         i < batch.bestMetricValues.size(); ++i) {
                        if (i != 0u) description << "; ";
                        description << "objective " << i + 1u << "="
                                    << batch.bestMetricValues[i];
                    }
                    return description.str();
                } else if constexpr (std::is_same_v<
                                             T,
                                             PhysicsSandboxCudaGateEntryEvaluator>) {
                    if (batch.bestScore < gate_entry::kMissScoreBase) {
                        return "Gate entry: " + FormatInterpolatedTimeMilliseconds(batch.bestTimeMs);
                    }
                    // kMissScoreBase + 1e6 per gate not passed + 100 x the penalty.
                    const double miss = batch.bestScore - gate_entry::kMissScoreBase;
                    const auto remaining = static_cast<std::size_t>(miss / 1e6);
                    const std::size_t gates = configured.gates.size();
                    std::ostringstream description;
                    description.precision(2);
                    description << std::fixed << "Gate miss: " << gates - std::min(gates, remaining) << "/" << gates
                                << " passed (penalty " << std::fmod(miss, 1e6) / 100.0 << ")";
                    return description.str();
                } else if constexpr (std::is_same_v<
                                             T,
                                             PhysicsSandboxCudaConditionTimeEvaluator>) {
                    return "Conditions first met at " + FormatRaceTimeMilliseconds(batch.bestTimeMs);
                } else {
                    return "Precise finish time: " +
                            FormatHumanDurationNanoseconds(
                                    static_cast<std::uint64_t>(
                                            batch.bestScore));
                }
            },
            evaluator);
}

// The batch size calibration chose, per device and setup
// (SearchExecutionContext::calibrationKey): a search started again on them
// starts at it, without measuring.
std::mutex rememberedBatchLock;
std::map<std::string, std::uint32_t> rememberedBatchSizes;
// The best size so far of a calibration that its search ended before: the next one begins there.
std::map<std::string, std::uint32_t> rememberedBatchStarts;

// Whether a search of this run of the program has driven attempts on an NVIDIA card: the driver keeps the stacks that its kernels got
// (400 to 850 MiB on an RTX 5060), and the next search runs on them.
std::atomic<bool> cudaStacksTaken{false};

// A GPU call that failed for want of the card's memory.
bool IsOutOfMemory(const forevervalidator::experimental::PhysicsSandboxError &error) {
    if (error.code == forevervalidator::experimental::PhysicsSandboxErrorCode::AllocationFailed) return true;
    const std::string &text = error.diagnostic;
    return text.find("out of memory") != std::string::npos || text.find("memory allocation") != std::string::npos ||
            text.find("hipErrorOutOfMemory") != std::string::npos ||
            text.find("cudaErrorMemoryAllocation") != std::string::npos;
}

std::optional<std::uint32_t> RememberedBatchSize(const std::string &key) {
    if (key.empty()) return std::nullopt;
    std::lock_guard<std::mutex> guard(rememberedBatchLock);
    const auto found = rememberedBatchSizes.find(key);
    if (found == rememberedBatchSizes.end()) return std::nullopt;
    return found->second;
}

void RememberBatchSize(const std::string &key, std::optional<std::uint32_t> size) {
    if (key.empty()) return;
    std::lock_guard<std::mutex> guard(rememberedBatchLock);
    if (size) rememberedBatchSizes[key] = *size;
    else rememberedBatchSizes.erase(key);
    rememberedBatchStarts.erase(key);
}

std::uint32_t RememberedBatchStart(const std::string &key) {   // (none: 0)
    std::lock_guard<std::mutex> guard(rememberedBatchLock);
    const auto found = rememberedBatchStarts.find(key);
    return found == rememberedBatchStarts.end() ? 0u : found->second;
}

void RememberBatchStart(const std::string &key, std::uint32_t size) {
    if (key.empty()) return;
    std::lock_guard<std::mutex> guard(rememberedBatchLock);
    rememberedBatchStarts[key] = size;
}

SearchResult RunGpuBasicBruteForce(
        const SearchExecutionContext &context,
        const EvaluationPlan &evaluationPlan,
        std::int64_t earliestMutationTimeMs,
        const PhysicsSandboxState &branch,
        const std::vector<PhysicsSandboxInputEvent>
                &originalBaselineInputs,
        bool autoPromoteBest,
        AttemptCollections collections,
        const TreeSearchSettings *treeSettings,
        std::chrono::steady_clock::time_point started,
        std::uint32_t windowsMetBefore) {
    using namespace forevervalidator::experimental;
    if (context.cudaModifiers == nullptr ||
        context.cudaEvaluator == nullptr ||
        (!context.calibrateCudaBatchSize &&
         context.cudaBatchSize == 0u)) {
        throw std::invalid_argument(
                "GPU search configuration is unavailable");
    }

    constexpr std::uint32_t calibrationInitialBatchSize = 1u;
    const std::uint32_t initialBatchSize = calibrationInitialBatchSize;
    // Fewer attempts at once than that are no search on a card: it says that the memory is too little, or waits for more and says so.
    constexpr std::uint32_t kLeastAtOnce = 64u;
    std::uint64_t freeAtStart = 0u;
    const auto queryLimits = [&]() {
        return QueryGpuCalibrationDeviceLimits(CandidateBackend(context));
    };
    {
        auto initialLimits = queryLimits();
        // (as the batch sizing's own margin: smaller batches fit what is left)
        const auto headroom = std::max<std::uint64_t>(512ull * 1024 * 1024,
                initialLimits.totalMemoryBytes / 100 * 6);
        if (initialLimits.freeMemoryBytes <= headroom) {
            // the maps kept loaded for later searches go first (their memory
            // comes back to the card's count a moment later on AMD)
            DropCachedGpuSandboxes(PhysicsBackend::Cuda);
            DropCachedGpuSandboxes(PhysicsBackend::Hip);
            const auto dropped = std::chrono::steady_clock::now();
            initialLimits = queryLimits();
            while (CandidateBackend(context) == forevervalidator::SimulationBackend::Hip &&
                   initialLimits.freeMemoryBytes <= headroom &&
                   std::chrono::steady_clock::now() - dropped < std::chrono::milliseconds(250)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                initialLimits = queryLimits();
            }
            diagnostics::Log("gpu: little memory free, maps kept for later searches dropped: %llu MiB free now",
                             static_cast<unsigned long long>(initialLimits.freeMemoryBytes >> 20));
        }
        // (with the stacks taken, what is free is all for the attempts: whether it is enough shows behind the baseline)
        const std::uint64_t needed = CandidateBackend(context) == forevervalidator::SimulationBackend::Cuda && cudaStacksTaken
                ? std::uint64_t{64u} << 20u : headroom;
        if (initialLimits.freeMemoryBytes <= needed) {
            constexpr std::uint64_t mib = 1024ull * 1024ull;
            throw std::runtime_error(
                    "GPU search rejected before probe: insufficient memory headroom (" +
                    std::to_string(initialLimits.freeMemoryBytes / mib) + " MiB free of " +
                    std::to_string(initialLimits.totalMemoryBytes / mib) + " MiB, " +
                    std::to_string(needed / mib) + " MiB kept free); reduce GPU memory use or search on the CPU");
        }
        freeAtStart = initialLimits.freeMemoryBytes;
    }
    // A card with the display watchdog (Windows ends a GPU run of ~2 s on a
    // card that shows the desktop, resetting the whole driver): every GPU
    // launch is kept under kWatchdogBudgetMs. FV runs the candidates'
    // timelines in launches of about kLaunchMilliseconds; batches get smaller
    // while one still runs longer.
    // (Windows resets the driver after 2 s; Linux's display watchdog waits longer)
#if defined(_WIN32)
    constexpr double kWatchdogBudgetMs = 1000.0;
#else
    constexpr double kWatchdogBudgetMs = 2500.0;
#endif
    // How long one GPU launch runs, about: a card that shows the desktop
    // draws it between two (AMD on Windows draws nothing during one).
    constexpr double kLaunchMilliseconds = 30.0;
    // The longest a launch may hold a card with the watchdog.
    const double launchBudgetMs = kWatchdogBudgetMs;
    // (for testing: FOREVERTAS_GPU_WATCHDOG=1 as if the card had it, =0 as if not)
    // (HIP reports none: an AMD card that shows the desktop has one, Windows
    // or Linux)
    const std::optional<std::string> watchdogSwitch = EnvironmentValue("FOREVERTAS_GPU_WATCHDOG");
    const bool watchdog = watchdogSwitch ? *watchdogSwitch != "0"
                                         : CandidateBackend(context) == forevervalidator::SimulationBackend::Hip ||
                                                   queryLimits().kernelWatchdog;
    if (watchdog) {
        diagnostics::Log("gpu: this card has the display watchdog: each GPU launch is kept under %.0f ms",
                         launchBudgetMs);
    }
    // the largest batch allowed while no calibration measures: what the
    // watchdog and the card's free memory held (halved when a batch did not
    // fit)
    std::uint32_t sizeCap = std::numeric_limits<std::uint32_t>::max();
    // A batch's time is about max(one candidate's whole timeline, size /
    // throughput): below one wave of the card, smaller batches take as long.
    // The last halving (its size before, and how long that took), to stop
    // halving once it no longer shortens the batches.
    std::uint32_t shrunkFrom = 0u;
    double shrunkFromMs = 0.0;
    bool shrinkingHelps = true;
    bool idleMapsDropped = false;
    // The batches measured: what a batch takes of the card's memory (and how
    // long its launches run, for calibration).
    CudaCalibrationSafetyPlanner calibrationSafety;
    // What the session gives up when its batch grows and finds too little (its
    // table of the map, which only makes it faster): counted as free.
    std::uint64_t releasableBytes = 0u;
    // What the session holds on the card (its last batch's count).
    std::uint64_t sessionBytes = 0u;
    const auto queryBatchLimits = [&]() {
        auto limits = queryLimits();
        limits.freeMemoryBytes = std::min(limits.freeMemoryBytes + releasableBytes, limits.totalMemoryBytes);
        limits.heldMemoryBytes = sessionBytes > releasableBytes ? sessionBytes - releasableBytes : 0u;
        return limits;
    };
    // The largest batch, up to `upTo`, whose session fits in what the card
    // has free now as FV allocates (GpuMemoryKeptFree stays free); nothing
    // before a batch was measured.
    // `cautious`: with the 15% FV adds to the allocation where the memory
    // runs out on all of the session (surely fits).
    // `growth`: the session grows in place (what it keeps is held already).
    // `givenBack`: what a session that is still held frees for the new one.
    const auto fittingBatch = [&](std::uint32_t upTo, bool cautious, bool growth = false,
                                  std::uint64_t givenBack = 0u) -> std::optional<std::uint32_t> {
        auto limits = queryBatchLimits();
        if (limits.totalMemoryBytes == 0u) return std::nullopt;
        limits.freeMemoryBytes = std::min(limits.freeMemoryBytes + givenBack, limits.totalMemoryBytes);
        const std::uint64_t kept = GpuMemoryKeptFree(limits.totalMemoryBytes, limits.freeMemoryBytes + (givenBack != 0u ? 0u : sessionBytes));
        if (limits.freeMemoryBytes <= kept) return 0u;
        return calibrationSafety.LargestFittingBatch(upTo, limits.freeMemoryBytes - kept, cautious, growth);
    };
    // The largest batch the card's memory holds: lowered when one did not
    // fit, measured again for every new session (it grows back when memory
    // frees).
    std::uint32_t memoryCap = std::numeric_limits<std::uint32_t>::max();
    // batches that did not fit since the last one that did
    std::uint32_t refusedInARow = 0u;
    // The largest session after a batch that ran out of memory while it ran (a
    // map's scripts asked for more): tried twice as large again a minute later.
    std::uint32_t runCap = std::numeric_limits<std::uint32_t>::max();
    std::chrono::steady_clock::time_point runCapUntil;
    // The session that runs the batches, and the attempts it holds.
    std::optional<PhysicsSandboxCudaSearchSession> session;
    std::uint32_t sessionCapacity = 0u;
    // The size that the calibration did not get memory for (0: none): it goes
    // on once there is room for that, tried after 2, 4, 8 ... 64 s.
    std::uint32_t calibrationCut = 0u;
    std::uint32_t calibrationStart = 1024u;
    std::uint64_t calibrationFrom = 0u;    // the attempts made before it (went on)
    std::chrono::seconds calibrationRetry{2};
    // when the memory was last looked at for larger batches
    auto memoryCheckedAt = std::chrono::steady_clock::now();
    // the card's free memory to wait for once the session is closed (its
    // memory comes back to the card's count a moment later on AMD; 0: none)
    std::uint64_t freeAfterClosing = 0u;
    // The card's free memory before a session was made or grown: one the
    // memory did not hold gives back what it took a moment later on AMD,
    // to be waited for before the next size is tried (up to 250 ms).
    std::uint64_t freeBeforeAttempt = 0u;
    // (CUDA counts freed memory at once)
    const bool freedLate = CandidateBackend(context) == forevervalidator::SimulationBackend::Hip;
    const auto attempting = [&]() {
        if (freedLate) freeBeforeAttempt = queryLimits().freeMemoryBytes;
    };
    const auto waitForMemory = [&](std::uint64_t freeBytes) {
        if (!freedLate) return;
        const auto started = std::chrono::steady_clock::now();
        while (freeBytes != 0u && queryLimits().freeMemoryBytes + (64ull << 20) < freeBytes &&
               std::chrono::steady_clock::now() - started < std::chrono::milliseconds(250))
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
    };
    // The maps kept loaded for later searches (this one keeps its own) go,
    // once. True: they went now.
    const auto dropIdleMaps = [&]() {
        if (idleMapsDropped) return false;
        idleMapsDropped = true;
        const std::uint64_t before = freedLate ? queryLimits().freeMemoryBytes : 0u;
        DropCachedGpuSandboxes(PhysicsBackend::Cuda);
        DropCachedGpuSandboxes(PhysicsBackend::Hip);
        if (freedLate) waitForMemory(before + (128ull << 20));
        return true;
    };
    // A session that the card's memory did not hold (other programs took some,
    // a map kept loaded for a later search holds some, a promoted best with
    // more inputs needs more per attempt): the maps kept for later go, and
    // batches as large as fit from now on, instead of the search failing. The
    // batches measured tell what surely fits: 3% fewer at a time down to that
    // (a refusal costs little: FV refuses before the large allocations); when
    // they say it fits, 3% fewer, after 10 refusals in a row twice as many each
    // time (up to half). A session that is only refused more keeps its size.
    // False: not even one attempt fits.
    const auto memoryRanOut = [&](std::uint32_t size, const std::string &diagnostic) {
        // (the failed allocation's error, still pending: else the next
        // launch reports it as its own)
        ClearPassingGpuError(PhysicsBackend::Cuda);
        ClearPassingGpuError(PhysicsBackend::Hip);
        waitForMemory(freeBeforeAttempt);
        freeBeforeAttempt = 0u;
        releasableBytes = 0u;
        const bool dropped = dropIdleMaps();
        if (size <= 1u) {
            if (dropped)
                diagnostics::Log("gpu: one attempt did not fit in the card's memory (%s): maps kept for later searches dropped",
                                 diagnostic.c_str());
            return dropped;
        }
        const std::optional<std::uint32_t> surely = fittingBatch(size, true);
        const bool floor = surely && *surely < size;
        const std::uint32_t percent =
                floor || refusedInARow < 10u ? 3u : std::min(50u, 3u << std::min(refusedInARow - 9u, 5u));
        std::uint32_t fits = size - std::max(1u, static_cast<std::uint32_t>(std::uint64_t{size} * percent / 100u));
        if (floor)
            fits = std::max({fits, *surely, 1u});
        else if (dropped)
            fits = size;  // (the maps dropped may have made the room)
        if (session && size > sessionCapacity) fits = std::max(fits, sessionCapacity);
        ++refusedInARow;
        memoryCap = fits;
        memoryCheckedAt = std::chrono::steady_clock::now();
        diagnostics::Log("gpu: a batch of %u did not fit in the card's memory (%s)%s: batches of %u from now on",
                         size, diagnostic.c_str(), dropped ? ", maps kept for later searches dropped" : "", fits);
        return true;
    };
    PhysicsSandboxCudaSearchConfiguration configuration;
    configuration.maximumBatchSize = initialBatchSize;
    configuration.launchMilliseconds = kLaunchMilliseconds;
    // (for testing: FOREVERTAS_GPU_LAUNCH_MS=0 runs a batch's timelines in
    // one launch, FOREVERTAS_GPU_SLICE_TICKS=N in slices of N ticks)
    if (const std::optional<std::string> value = EnvironmentValue("FOREVERTAS_GPU_LAUNCH_MS")) {
        configuration.launchMilliseconds = std::max(0.0, std::atof(value->c_str()));
    }
    if (const std::optional<std::string> value = EnvironmentValue("FOREVERTAS_GPU_SLICE_TICKS")) {
        configuration.launchTicksForTesting =
                static_cast<std::uint32_t>(std::strtoul(value->c_str(), nullptr, 10));
    }
    configuration.earliestMutationTimeMs = earliestMutationTimeMs;
    configuration.evaluationStartTimeMs = evaluationPlan.startTimeMs;
    configuration.evaluationEndTimeMs = evaluationPlan.endTimeMs;
    configuration.modifiers = *context.cudaModifiers;
    configuration.evaluator = *context.cudaEvaluator;
    const bool orderedReference = context.condition && context.condition->UsesLastImprovementState();
    const bool externallyOrdered = context.control && context.control->leaseOrderedCpuAttempt;
    if (orderedReference && context.control && context.control->claimIterations) {
        throw std::invalid_argument("Last-improvement car fields need one authoritative candidate sequence.");
    }
    if (externallyOrdered && (!orderedReference || !context.control->attemptCompleted ||
                              context.calibrateCudaBatchSize)) {
        throw std::invalid_argument("External ordering needs last-improvement conditions and a fixed batch.");
    }
    configuration.orderedAdmission = orderedReference;
    configuration.candidatesPerBaseline = collections.attempts;
    if (orderedReference) configuration.scoringReadFields = context.condition->LastImprovementReads();
    std::shared_ptr<const std::vector<NativeConditionReading>> acceptedReadings;
    const auto bindReference = [&](const std::vector<NativeConditionReading> *readings) {
        auto bound = context.condition->BakeLastImprovementReferences(readings);
        if (!bound) throw std::runtime_error("The accepted engine scoring state is unavailable.");
        bound->windowsMetBefore = windowsMetBefore;
        bound->lastImprovementTimeSeconds = configuration.condition
                ? configuration.condition->lastImprovementTimeSeconds : context.searchStartedTimeSeconds;
        bound->lastRestartTimeSeconds = configuration.condition
                ? configuration.condition->lastRestartTimeSeconds : context.searchStartedTimeSeconds;
        return std::move(*bound);
    };
    const auto nativeReadingsOf = [&](const PhysicsSandboxCudaSearchBatch &batch) {
        std::vector<NativeConditionReading> readings;
        readings.reserve(batch.bestScoringReadings.size());
        for (const auto &read : batch.bestScoringReadings)
            readings.push_back({read.source, {read.x, read.y, read.z, read.vector}});
        return std::make_shared<const std::vector<NativeConditionReading>>(std::move(readings));
    };
    const auto nativeIncumbent = [&](const PhysicsSandboxCudaSearchBatch &batch) {
        PhysicsSandboxCudaSearchIncumbent result;
        result.mutation = batch.bestIsMutation;
        result.candidateId = batch.bestCandidateId;
        result.mutationCount = batch.bestMutationCount;
        result.evaluationTick = batch.bestEvaluationTick;
        result.score = batch.bestScore;
        result.timeMs = batch.bestTimeMs;
        result.detail0 = batch.bestDetail0;
        result.detail1 = batch.bestDetail1;
        result.preciseFinish = std::holds_alternative<PhysicsSandboxCudaFinishTimeEvaluator>(configuration.evaluator);
        result.objectiveScores = batch.bestObjectiveScores;
        result.metricValues = batch.bestMetricValues;
        return result;
    };
    std::optional<GpuSegmentEscalation> segmentEscalation;
    // With the last improvement's car the number of changed segments follows
    // from the attempt's number, not from the size of the batches.
    std::optional<SegmentSchedule> segmentSchedule;
    if (treeSettings != nullptr) {
        std::int64_t first = std::numeric_limits<std::int64_t>::max();
        std::int64_t last = 0;
        for (const auto &modifier : configuration.modifiers) {
            std::visit([&](const auto &value) {
                first = std::min(first, value.window.minimumTimeMs);
                last = std::max(last, value.window.maximumTimeMs);
            }, modifier);
        }
        for (const auto &range : TreeSegmentRanges(
                     first, std::min(last, evaluationPlan.endTimeMs),
                     treeSettings->segmentCount, context.tickDurationMs)) {
            configuration.mutationSegments.push_back(
                    {range.minimumTimeMs, range.maximumTimeMs});
        }
        if (configuration.mutationSegments.empty()) {
            throw std::invalid_argument("GPU tree search has no mutable segments");
        }
        const auto segmentCount = static_cast<std::uint32_t>(configuration.mutationSegments.size());
        if (orderedReference) {
            segmentSchedule.emplace(segmentCount, *treeSettings);
            configuration.changedSegmentCount = segmentSchedule->ChangedSegments(0u);
        } else {
            segmentEscalation.emplace(segmentCount, treeSettings->branchedSegmentCount,
                                      treeSettings->escalateAfterTrees);
            configuration.changedSegmentCount = segmentEscalation->ChangedSegmentCount();
        }
    }
    if (context.condition != nullptr) {
        configuration.condition = orderedReference ? bindReference(nullptr) : context.condition->cuda;
        configuration.condition->windowsMetBefore = windowsMetBefore;
        configuration.condition->lastImprovementTimeSeconds =
                context.searchStartedTimeSeconds;
        configuration.condition->lastRestartTimeSeconds =
                context.searchStartedTimeSeconds;
    } else if (std::holds_alternative<
                       PhysicsSandboxCudaScriptedEvaluator>(
                               configuration.evaluator)) {
        configuration.condition.emplace();
        PhysicsSandboxCudaConditionInstruction always;
        always.opcode = PhysicsSandboxCudaConditionOpcode::Constant;
        always.x = 1.0;
        configuration.condition->instructions.push_back(always);
        configuration.condition->lastImprovementTimeSeconds =
                context.searchStartedTimeSeconds;
        configuration.condition->lastRestartTimeSeconds =
                context.searchStartedTimeSeconds;
    }
    configuration.captureBestState = !context.resolveCudaWinner;
    const std::optional<std::uint32_t> remembered =
            context.calibrateCudaBatchSize
            ? RememberedBatchSize(context.calibrationKey) : std::nullopt;
    if (remembered) {
        diagnostics::Log("gpu calibration: %u candidates, as calibrated for this setup before", *remembered);
    }
    std::uint32_t fixedBatchSize = externallyOrdered ? 1u
            : remembered ? *remembered : context.cudaBatchSize;
    diagnostics::Log("gpu session: creating, batches up to %u", configuration.maximumBatchSize);
    const auto sessionStarted = std::chrono::steady_clock::now();
    for (;;) {
        attempting();
        auto created = CreatePhysicsSandboxCudaSearchSession(context.sandbox, configuration);
        // too big for the card's memory (a long run's per-attempt memory):
        // fewer attempts at once
        if (!created && IsOutOfMemory(created.Error()) &&
            memoryRanOut(configuration.maximumBatchSize, created.Error().diagnostic)) {
            configuration.maximumBatchSize = std::min({configuration.maximumBatchSize, sizeCap, memoryCap});
            continue;
        }
        session.emplace(Require(std::move(created), "creating resident GPU search session"));
        refusedInARow = 0u;
        freeBeforeAttempt = 0u;
        break;
    }
    diagnostics::Log("gpu session: created in %lld ms",
                     static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - sessionStarted).count()));
    loggedGpuBatches = 0u;
    loggedLongestLaunch = 0.0;
    std::optional<CudaBatchCalibrator> calibrator;
    if (context.calibrateCudaBatchSize && !remembered) {
        calibrator.emplace(CudaBatchCalibrator::Settings{});
    }
    // Keep calibration from consuming a bounded search before mutations begin.
    constexpr std::uint64_t maximumCalibrationCandidates = 1'000'000u;
    const std::uint64_t calibrationCandidateBudget =
            context.control != nullptr &&
                            context.control->iterationLimit
                    ? std::min<std::uint64_t>(
                              maximumCalibrationCandidates,
                              std::max<std::uint64_t>(
                                      1u,
                                      *context.control->iterationLimit / 10u))
                    : maximumCalibrationCandidates;
    sessionCapacity = configuration.maximumBatchSize;
    // The session closed to be made again (its memory to wait for).
    const auto closeSession = [&]() {
        if (session && sessionBytes != 0u)
            freeAfterClosing = queryLimits().freeMemoryBytes + sessionBytes;
        session.reset();
    };
    std::uint64_t iterations = 0u;
    // A session made again for a new baseline (a promoted best, another
    // device's best), as large as the batches chosen if that fits now (this
    // search's own session is gone, or `previous`, whose memory the new one
    // takes over: batches grow back after a shortage), smaller while one does
    // not fit; none when the search was stopped while not one attempt fitted.
    const auto remakeSession = [&](std::optional<PhysicsSandboxCudaSearchSession> previous, const char *what) {
        std::uint32_t capacity =
                std::min({calibrator ? (calibrator->Complete() ? calibrator->BestBatchSize()
                                                               : calibrator->CurrentBatchSize())
                                     : fixedBatchSize,
                          sizeCap, runCap});
        // (not one attempt fits beside what other programs hold just now, or so few that it is no search: it waits for them, up to two minutes)
        constexpr auto kLongestShortage = std::chrono::minutes(2);
        const auto shortageStarted = std::chrono::steady_clock::now();
        bool shortage = false;
        {
            // (the closed session's memory comes back to the card's count a
            // moment later on AMD)
            waitForMemory(freeAfterClosing);
            freeAfterClosing = 0u;
            const std::uint32_t before = memoryCap;
            memoryCap = std::numeric_limits<std::uint32_t>::max();
            const std::uint32_t least = std::min(capacity, kLeastAtOnce);
            std::optional<std::uint32_t> fits = fittingBatch(capacity, false, false, previous ? sessionBytes : 0u);
            while (fits && *fits < least && std::chrono::steady_clock::now() - shortageStarted < kLongestShortage) {
                if (!dropIdleMaps()) {
                    if (!shortage) {
                        diagnostics::Log("gpu: %u attempts fit in the card's memory now (%llu MiB free): waiting for other programs", *fits,
                                         static_cast<unsigned long long>(queryLimits().freeMemoryBytes >> 20));
                        ReportProgress(context.control, SearchProgressStage::WaitingForGpuMemory, iterations);
                    }
                    shortage = true;
                    if (StopRequested(context.control)) return;   // (no session: the search ends with its best)
                    CheckCancellation(context.control);
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                fits = fittingBatch(capacity, false, false, previous ? sessionBytes : 0u);
            }
            if (fits && *fits < capacity) {
                capacity = std::max(1u, *fits);
                memoryCap = capacity;
            }
            if (memoryCap != before && (memoryCap < before || before != std::numeric_limits<std::uint32_t>::max()))
                diagnostics::Log("gpu: batches of %u fit in the card's memory now (%llu MiB free)", capacity,
                                 static_cast<unsigned long long>(queryLimits().freeMemoryBytes >> 20));
        }
        const std::uint32_t wanted = capacity;
        configuration.maximumBatchSize = capacity;
        for (;;) {
            attempting();
            // (a session taken over that does not fit is freed: that memory
            // too comes back a moment later on AMD)
            if (freedLate && previous) freeBeforeAttempt += sessionBytes;
            auto made = previous ? PromotePhysicsSandboxCudaSearchSession(
                                           context.sandbox, std::move(*previous), configuration)
                                 : CreatePhysicsSandboxCudaSearchSession(context.sandbox, configuration);
            previous.reset();  // (taken, whatever came of it)
            if (!made && IsOutOfMemory(made.Error()) &&
                memoryRanOut(configuration.maximumBatchSize, made.Error().diagnostic)) {
                configuration.maximumBatchSize = std::min({configuration.maximumBatchSize, sizeCap, memoryCap});
                continue;
            }
            if (!made && IsOutOfMemory(made.Error()) &&
                std::chrono::steady_clock::now() - shortageStarted < kLongestShortage) {
                if (!shortage) {
                    diagnostics::Log("gpu: not one attempt fits in the card's memory now (%s): waiting for other programs",
                                     made.Error().diagnostic.c_str());
                    ReportProgress(context.control, SearchProgressStage::WaitingForGpuMemory, iterations);
                }
                shortage = true;
                const auto retry = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                std::optional<std::uint32_t> fits;
                do {
                    if (StopRequested(context.control)) return;   // (no session: the search ends with its best)
                    CheckCancellation(context.control);
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    fits = fittingBatch(wanted, false);
                } while (fits.value_or(0u) == 0u && std::chrono::steady_clock::now() < retry);
                if (fits.value_or(0u) != 0u) {
                    configuration.maximumBatchSize = *fits;
                    memoryCap = *fits < wanted ? *fits : std::numeric_limits<std::uint32_t>::max();
                }
                continue;
            }
            session.emplace(Require(std::move(made), what));
            if (shortage) ReportProgress(context.control, SearchProgressStage::Mutations, iterations);
            refusedInARow = 0u;
            freeBeforeAttempt = 0u;
            break;
        }
        sessionCapacity = configuration.maximumBatchSize;
    };
    const std::uint64_t timelineTickCount =
            static_cast<std::uint64_t>(
                    (evaluationPlan.endTimeMs -
                     earliestMutationTimeMs) /
                    context.tickDurationMs) +
            1u;

    BestIteration best;
    std::uint64_t deviceBatches = 0u;
    std::uint64_t evaluatorCalls = 0u;
    std::uint64_t mutationImprovementCount = 0u;
    std::uint64_t totalMutationCount = 0u;
    std::optional<std::chrono::steady_clock::duration>
            lastImprovementElapsed;
    auto lastLiveReport = started - std::chrono::milliseconds(100);
    const auto reportLive = [&](bool force) {
        const auto now = std::chrono::steady_clock::now();
        if (!force &&
            now - lastLiveReport < std::chrono::milliseconds(100)) {
            return;
        }
        ReportLive(context.control,
                   best,
                   iterations,
                   evaluatorCalls,
                   mutationImprovementCount,
                   totalMutationCount,
                   now - started,
                   lastImprovementElapsed);
        lastLiveReport = now;
    };
    const auto adoptBest =
            [&](PhysicsSandboxCudaSearchBatch &batch) {
                if (!batch.bestValid ||
                    (!batch.bestChanged && best.evaluation.has_value())) {
                    return;
                }
                best.source = batch.bestIsMutation
                        ? SearchWinnerSource::Mutation
                        : SearchWinnerSource::Baseline;
                best.iterationIndex = batch.bestCandidateId;
                best.mutationCount = batch.bestMutationCount;
                best.evaluationTick = batch.bestEvaluationTick;
                best.detail0 = batch.bestDetail0;
                best.detail1 = batch.bestDetail1;
                best.evaluation = EvaluationSample{
                        batch.bestScore,
                        batch.bestTimeMs,
                        CudaEvaluationDescription(
                                *context.cudaEvaluator, batch),
                        batch.bestObjectiveScores,
                        batch.bestMetricValues};
                const auto conditionContext = [&]() {
                    ConditionExecutionContext at{
                            batch.bestIsMutation
                                    ? batch.bestCandidateId.value_or(0u) + 1u
                                    : 0u,
                            configuration.condition
                                    ? configuration.condition->lastImprovementTimeSeconds
                                    : 0.0,
                            configuration.condition
                                    ? configuration.condition->lastRestartTimeSeconds
                                    : 0.0,
                            batch.evaluationCurrentTimeSeconds};
                    at.seedLastImprovement = orderedReference && !batch.bestIsMutation;
                    at.lastImprovementNativeReadings = acceptedReadings;
                    return at;
                };
                if (context.control && context.control->recordWindowClock) {
                    auto tape=std::make_shared<WindowClockEvidence>(); tape->batch=true;
                    tape->record(0u,conditionContext()); best.clock=std::move(tape);
                }
                if (batch.bestSnapshot) {
                    best.view = batch.bestState;
                    best.snapshot = std::move(*batch.bestSnapshot);
                } else if (context.resolveCudaWinner) {
                    const std::uint64_t absoluteTick =
                            static_cast<std::uint64_t>(
                                    evaluationPlan.startTimeMs /
                                    context.tickDurationMs) +
                            batch.bestEvaluationTick;
                    if (absoluteTick >
                        std::numeric_limits<std::uint32_t>::max()) {
                        throw std::overflow_error(
                                "GPU winner tick is out of range");
                    }
                    SearchExecutionContext::ResolvedCudaWinner resolved =
                            context.resolveCudaWinner(
                                    batch.bestInputs,
                                    evaluationPlan.startTimeMs,
                                    static_cast<std::uint32_t>(absoluteTick),
                                    conditionContext());
                    best.view = resolved.view;
                    best.snapshot = std::move(resolved.snapshot);
                    const bool preciseFinish = std::holds_alternative<
                                PhysicsSandboxCudaFinishTimeEvaluator>(
                                *context.cudaEvaluator);
                    // (what each one got, and the GPU's inputs: not lost)
                    const auto parityError = [&](const std::string &what) {
                        std::ostringstream message;
                        message.precision(17);
                        message << "GPU/optimized CPU parity error: winner " << what << '\n';
                        if (preciseFinish) {
                            message << "GPU: finish at " << batch.bestScore / 1e9 << " s\n"
                                    << "CPU: ";
                            if (best.view.finishTime)
                                message << "finish at "
                                        << static_cast<double>(best.view.finishTime->estimatedNs) / 1e9
                                        << " s\n";
                            else
                                message << "no finish\n";
                        } else {
                            message << "GPU: score " << batch.bestScore << " at " << batch.bestTimeMs
                                    << " ms\nCPU: ";
                            if (resolved.evaluation)
                                message << "score " << resolved.evaluation->score << " at "
                                        << resolved.evaluation->timeMs << " ms ("
                                        << resolved.evaluation->description << ")\n";
                            else
                                message << "the target is not reached\n";
                        }
                        message << kParityErrorInputsLine << '\n'
                                << FormatInputScript(batch.bestInputs);
                        return std::runtime_error(message.str());
                    };
                    if (preciseFinish) {
                        if (!best.view.finishTime ||
                            static_cast<double>(
                                    best.view.finishTime->estimatedNs) !=
                                    batch.bestScore) {
                            throw parityError("finish time disagrees");
                        }
                    }
                    if (!resolved.evaluation) {
                        throw parityError("has no optimized CPU evaluation");
                    }
                    const auto agrees = ParityAgrees;
                    const auto scoreAgrees =
                            std::holds_alternative<PhysicsSandboxCudaDistanceEvaluator>(*context.cudaEvaluator)
                            ? DistanceParityAgrees
                            : std::holds_alternative<PhysicsSandboxCudaGateEntryEvaluator>(*context.cudaEvaluator)
                            ? GateParityAgrees
                            : ParityAgrees;
                    if (!preciseFinish &&
                        (!scoreAgrees(resolved.evaluation->score,
                                      batch.bestScore) ||
                         !agrees(resolved.evaluation->timeMs,
                                 batch.bestTimeMs))) {
                        throw parityError("metric disagrees");
                    }
                    if (std::holds_alternative<
                                PhysicsSandboxCudaScriptedEvaluator>(
                                    *context.cudaEvaluator)) {
                        if (resolved.evaluation->objectiveScores.size() !=
                                    batch.bestObjectiveScores.size() ||
                            resolved.evaluation->metricValues.size() !=
                                    batch.bestMetricValues.size()) {
                            throw parityError("scripted objective count disagrees");
                        }
                        for (std::size_t i = 0u;
                             i < batch.bestObjectiveScores.size(); ++i) {
                            if (!agrees(
                                        resolved.evaluation->objectiveScores[i],
                                        batch.bestObjectiveScores[i]) ||
                                !agrees(
                                        resolved.evaluation->metricValues[i],
                                        batch.bestMetricValues[i])) {
                                throw parityError("the target's line " + std::to_string(i + 1u) + " disagrees (GPU " +
                                                  std::to_string(batch.bestObjectiveScores[i]) + " with value " +
                                                  std::to_string(batch.bestMetricValues[i]) + ", CPU " +
                                                  std::to_string(resolved.evaluation->objectiveScores[i]) + " with value " +
                                                  std::to_string(resolved.evaluation->metricValues[i]) + ")");
                            }
                        }
                    }
                    best.evaluation = std::move(resolved.evaluation);
                } else {
                    throw std::runtime_error(
                            "GPU winner state was not captured");
                }
                best.inputs = std::move(batch.bestInputs);
            };
    CheckCancellation(context.control);
    ReportProgress(context.control, SearchProgressStage::Baseline, 0u);
    const auto cancelSubmission = [&]() {
        return context.control != nullptr &&
                context.control->cancellationRequested && context.control->cancellationRequested();
    };
    // the baseline is a batch on the device too: in the search's turn
    DeviceTurn baselineTurn(context.control, CandidateBackend(context), true);
    const auto baselineStarted = std::chrono::steady_clock::now();
    const auto tooLittleMemory = [&](const std::string &why, std::uint64_t needed) {
        constexpr std::uint64_t mib = 1024ull * 1024ull;
        return std::runtime_error("The graphics card has too little free memory for this search: " + why +
                                  (needed > freeAtStart ? " About " + std::to_string(needed / mib) + " MiB have to be free when it starts, and " +
                                                                  std::to_string(freeAtStart / mib) + " MiB were."
                                                        : std::string()) +
                                  " Close other programs that use the card (games, browsers), or search on the CPU.");
    };
    PhysicsSandboxResult<PhysicsSandboxCudaSearchBatch> driven = session->EvaluateBaseline(cancelSubmission);
    if (!driven && IsOutOfMemory(driven.Error()))
        throw tooLittleMemory(std::to_string(freeAtStart >> 20u) + " MiB are free, less than its programs take by themselves (" + driven.Error().diagnostic + ").", 0u);
    PhysicsSandboxCudaSearchBatch baseline = Require(std::move(driven), "evaluating GPU baseline");
    if (CandidateBackend(context) == forevervalidator::SimulationBackend::Cuda) cudaStacksTaken = true;
    const auto baselineDone = std::chrono::steady_clock::now();
    baselineTurn.release();
    ReportCudaBatchProfile(
            "baseline",
            baseline,
            timelineTickCount,
            baselineDone - baselineStarted);
    const auto baselineElapsed = baselineDone - baselineStarted;
    diagnostics::Log("gpu baseline: %s, score %.9g at %.1f ms",
                     baseline.bestChanged ? "scored" : "no score", baseline.bestScore, baseline.bestTimeMs);
    calibrationSafety.Observe(CudaCalibrationProfile(baseline, sessionCapacity));
    sessionBytes = baseline.metrics.residentDeviceBytes;
    if (!externallyOrdered && baseline.metrics.bytesPerCandidate != 0u && !baseline.cancelled) {
        // The kernels' stacks are taken now, and stay: what is free beside them is all that this search gets.
        std::uint32_t least = std::min(kLeastAtOnce, calibrator ? kLeastAtOnce : fixedBatchSize);
        if (context.control != nullptr && context.control->iterationLimit)
            least = static_cast<std::uint32_t>(std::min<std::uint64_t>(least, *context.control->iterationLimit));
        std::optional<std::uint32_t> fits = fittingBatch(least, true, true);
        if (fits && *fits < least && dropIdleMaps()) fits = fittingBatch(least, true, true);
        if (fits && *fits < least) {
            const std::uint64_t left = queryLimits().freeMemoryBytes + sessionBytes, stacks = freeAtStart > left ? freeAtStart - left : 0u;
            throw tooLittleMemory("its programs take " + std::to_string(stacks >> 20u) + " MiB by themselves, and " + std::to_string(left >> 20u) +
                                          " MiB are left for its attempts, room for " + std::to_string(*fits) + " at once.",
                                  calibrationSafety.BytesToStart(256u, stacks, queryLimits().totalMemoryBytes));
        }
    }
    if (calibrator) {
        // From the device's resident threads (one wave), the baseline's single candidate as the latency.
        const CudaCalibrationBatchProfile profile = CudaCalibrationProfile(baseline, sessionCapacity);
        const std::uint64_t resident = static_cast<std::uint64_t>(profile.simulationActiveBlocksPerMultiprocessor) *
                profile.simulationThreadsPerBlock * queryLimits().multiprocessorCount;
        std::uint32_t start = 1024u;
        while (start < 65536u && start < resident) start *= 2u;
        if (resident == 0u) start = 4096u;
        start = std::max(start, RememberedBatchStart(context.calibrationKey));
        calibrationStart = start;
        CudaBatchCalibrator::Settings settings;
        settings.startBatchSize = start;
        settings.latencySeconds = std::chrono::duration<double>(baselineElapsed).count();
        calibrator.emplace(settings);
    }
    if (baseline.cancelled) {
        throw SearchCancelled();
    }
    // (calibration too: it starts at the device's resident threads, not at one candidate)
    if (baseline.metrics.reservationBytesPerCandidate == 0 &&
        // (FV says what a candidate and a lane take: nothing to measure)
        baseline.metrics.bytesPerCandidate == 0u && (calibrator || fixedBatchSize > 1u) &&
        (context.control == nullptr || !context.control->iterationLimit ||
         *context.control->iterationLimit > 1u)) {
        // A second bounded measurement separates fixed scene storage from
        // per-candidate storage. The disposable session cannot promote a probe
        // winner or consume the real search's candidate sequence.
        const auto decision = calibrationSafety.Evaluate(2u, 0u,
                queryLimits());
        if (!decision.safe)
            throw std::runtime_error("Manual GPU safety probe rejected: " + decision.reason +
                    "; choose one attempt at once or search on the CPU");
        auto probeConfiguration = configuration;
        probeConfiguration.maximumBatchSize = 2u;
        auto probe = Require(CreatePhysicsSandboxCudaSearchSession(context.sandbox, probeConfiguration),
                             "creating bounded manual GPU safety probe");
        const DeviceTurn probeTurn(context.control, CandidateBackend(context), true);
        const auto probeBaseline = Require(probe.EvaluateBaseline(cancelSubmission),
                                           "evaluating manual GPU safety probe baseline");
        if (probeBaseline.cancelled) throw SearchCancelled();
        const auto measurement = Require(probe.RunBatch(0u, 2u, cancelSubmission),
                                         "measuring bounded manual GPU safety probe");
        if (measurement.cancelled) throw SearchCancelled();
        calibrationSafety.Observe(CudaCalibrationProfile(measurement, 2u));
    }
    evaluatorCalls += baseline.evaluatorCalls;
    adoptBest(baseline);
    const auto orderedSample = [&](const PhysicsSandboxCudaSearchBatch &batch,
                                   std::optional<std::uint64_t> candidate) {
        SearchLiveUpdate row;
        row.winnerSource = candidate ? SearchWinnerSource::Mutation : SearchWinnerSource::Baseline;
        row.winningIterationIndex = candidate;
        row.winningMutationCount = best.mutationCount;
        row.bestScore = best.evaluation->score;
        row.bestEvaluationTimeMs = best.evaluation->timeMs;
        row.bestEvaluationDescription = best.evaluation->description;
        row.bestState = best.view;
        row.bestInputs = best.inputs;
        row.objectiveScores = best.evaluation->objectiveScores;
        row.metricValues = best.evaluation->metricValues;
        row.orderedReadings = nativeReadingsOf(batch);
        return row;
    };
    if (externallyOrdered) {
        if (!baseline.bestValid || !best.evaluation) throw NoEligibleEvaluation();
        context.control->attemptCompleted(std::nullopt, orderedSample(baseline, std::nullopt));
    } else if (orderedReference) {
        if (!baseline.bestValid) throw NoEligibleEvaluation();
        acceptedReadings = nativeReadingsOf(baseline);
        configuration.condition = bindReference(acceptedReadings.get());
        configuration.incumbent = nativeIncumbent(baseline);
        // The baseline bypassed its reference-dependent rules. The
        // competitive program has a different shape; set it up once and
        // keep its constant slots stable across subsequent admissions.
        const DeviceTurn baselineBindingTurn(context.control, CandidateBackend(context), true);
        closeSession();
        Require(context.sandbox.RestoreState(branch), "restoring the branch for reference conditions");
        remakeSession(std::nullopt, "creating the competitive reference condition program");
    }
    reportLive(true);
    if (calibrator) {
        ReportCudaBatchSize(
                context.control, calibrator->CurrentBatchSize());
        ReportProgress(
                context.control, SearchProgressStage::Calibration, 0u);
    } else {
        if (remembered) ReportCudaBatchSize(context.control, fixedBatchSize);
        ReportProgress(
                context.control, SearchProgressStage::Mutations, 0u);
    }

    // (a machine of a group starts at its own range; GPUs sharing a sequence claim instead)
    std::uint64_t iterationIndex = context.control != nullptr ? context.control->iterationIndexOffset : 0u;
    const std::uint64_t firstIteration = iterationIndex;
    bool sizedByCollection = false;
    bool sessionChanged = true;   // the next batch is the first since the session was made or grown
    // What the session mutates: the base run, then each promoted best.
    std::vector<PhysicsSandboxInputEvent> mutationBaseline = originalBaselineInputs;
    const auto differsFromBase = [&](const std::vector<PhysicsSandboxInputEvent> &inputs) {
        return !std::equal(inputs.begin(), inputs.end(), mutationBaseline.begin(), mutationBaseline.end(), SameInputEvent);
    };
    const auto differsFromOriginal = [&](const std::vector<PhysicsSandboxInputEvent> &inputs) {
        return !std::equal(inputs.begin(), inputs.end(), originalBaselineInputs.begin(), originalBaselineInputs.end(),
                           SameInputEvent);
    };
    // What the session has to beat, for one made again: this device's best;
    // while that is another device's run, that run (its baseline, judged again);
    // ordered: as the session's own judge knows it.
    bool baselineToBeat = false;
    std::optional<PhysicsSandboxCudaSearchIncumbent> orderedBest = configuration.incumbent;
    bool resetOrderedJudge = false;
    const auto bestIncumbent = [&]() {
        PhysicsSandboxCudaSearchIncumbent incumbent;
        incumbent.mutation = best.source == SearchWinnerSource::Mutation;
        incumbent.candidateId = best.iterationIndex;
        incumbent.mutationCount = best.mutationCount;
        incumbent.evaluationTick = best.evaluationTick;
        incumbent.score = best.evaluation->score;
        incumbent.timeMs = best.evaluation->timeMs;
        incumbent.detail0 = best.detail0;
        incumbent.detail1 = best.detail1;
        incumbent.preciseFinish = std::holds_alternative<PhysicsSandboxCudaFinishTimeEvaluator>(*context.cudaEvaluator);
        incumbent.objectiveScores = best.evaluation->objectiveScores;
        incumbent.metricValues = best.evaluation->metricValues;
        return incumbent;
    };
    // Another device's best becomes what this one mutates and has to beat.
    const auto adoptShared = [&](std::vector<PhysicsSandboxInputEvent> shared) {
        std::optional<PhysicsSandboxCudaSearchSession> previous;
        if (session) previous.emplace(std::move(*session));
        session.reset();
        Require(context.sandbox.RestoreState(branch),
                "restoring GPU branch for a shared best");
        Require(context.sandbox.ReplaceInputs(shared),
                "taking another GPU's best as baseline");
        configuration.incumbent.reset();
        remakeSession(std::move(previous), "creating GPU search session from a shared best");
        if (!session) return;
        DeviceTurn adoptedTurn(context.control, CandidateBackend(context), true);
        const PhysicsSandboxCudaSearchBatch adopted = Require(
                session->EvaluateBaseline(cancelSubmission),
                "evaluating another GPU's best");
        adoptedTurn.release();
        if (adopted.cancelled) throw SearchCancelled();
        evaluatorCalls += adopted.evaluatorCalls;
        mutationBaseline = std::move(shared);
        baselineToBeat = true;
        sessionChanged = true;
    };
    // This device's best becomes what it mutates (ordered: as its own judge knows it).
    const auto promoteBest = [&](const std::optional<PhysicsSandboxCudaSearchIncumbent> &ordered) {
        const auto promoteStarted = std::chrono::steady_clock::now();
        // the session leaves its device memory to the one made in its place
        std::optional<PhysicsSandboxCudaSearchSession> previous;
        if (session) previous.emplace(std::move(*session));
        session.reset();
        const auto sessionClosed = std::chrono::steady_clock::now();
        Require(context.sandbox.RestoreState(branch),
                "restoring GPU branch for promoted baseline");
        Require(context.sandbox.ReplaceInputs(best.inputs),
                "promoting GPU best inputs to baseline");
        const auto baselineReplaced = std::chrono::steady_clock::now();
        mutationBaseline = best.inputs;
        if (!best.evaluation) {
            throw std::runtime_error(
                    "promoted GPU incumbent is unavailable");
        }
        baselineToBeat = false;
        configuration.incumbent = ordered ? *ordered : bestIncumbent();
        remakeSession(std::move(previous), "recreating promoted GPU search session");
        sessionChanged = true;
        if (CudaBatchProfilingEnabled()) {
            const auto ms = [](auto from, auto to) {
                return std::chrono::duration<double, std::milli>(to - from).count();
            };
            const auto created = std::chrono::steady_clock::now();
            std::clog << "forevertas_cuda_promote close_ms=" << ms(promoteStarted, sessionClosed)
                      << " baseline_ms=" << ms(sessionClosed, baselineReplaced)
                      << " create_ms=" << ms(baselineReplaced, created) << '\n'
                      << std::flush;
        }
    };
    // A batch ran out of the card's memory while it ran: its session may have
    // lost a buffer (a map's scripts give theirs back before they ask for
    // more), so it never runs again. One is made anew, for the same attempts:
    // as large when the maps kept for later searches made room, else half.
    // False: one attempt alone does not fit.
    const auto recoverSession = [&](std::uint32_t size, const std::string &diagnostic) {
        ClearPassingGpuError(PhysicsBackend::Cuda);
        ClearPassingGpuError(PhysicsBackend::Hip);
        if (!dropIdleMaps()) {
            if (sessionCapacity <= 1u) return false;
            runCap = sessionCapacity > size ? size : std::max(1u, size - std::max(1u, size / 2u));
            runCapUntil = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        }
        diagnostics::Log("gpu: a batch of %u ran out of the card's memory (%s): the session is made again for batches up to %u",
                         size, diagnostic.c_str(), std::min(runCap, sessionCapacity));
        closeSession();
        if (externallyOrdered) return resetOrderedJudge = true;   // (made with the attempt's reference)
        Require(context.sandbox.RestoreState(branch), "restoring GPU branch after a memory shortage");
        if (differsFromOriginal(mutationBaseline))
            Require(context.sandbox.ReplaceInputs(mutationBaseline), "restoring GPU inputs after a memory shortage");
        configuration.incumbent.reset();
        if (orderedReference)
            configuration.incumbent = orderedBest;
        else if (!baselineToBeat && best.evaluation)
            configuration.incumbent = bestIncumbent();
        remakeSession(std::nullopt, "making the GPU search session again after a memory shortage");
        if (session && !configuration.incumbent) {
            DeviceTurn turn(context.control, CandidateBackend(context), true);
            const PhysicsSandboxCudaSearchBatch judged = Require(
                    session->EvaluateBaseline(cancelSubmission), "evaluating the baseline after a memory shortage");
            turn.release();
            if (judged.cancelled) throw SearchCancelled();
            evaluatorCalls += judged.evaluatorCalls;
        }
        sessionChanged = true;
        return true;
    };
    // While improvements are collected (attempt_collections.h): the
    // collection whose base this is, and whether a better run waits.
    std::optional<std::uint64_t> collection;
    bool collectedBetter = false;
    std::optional<PhysicsSandboxCudaSearchIncumbent> collectedIncumbent;
    // True: the session was made again.
    const auto enterCollection = [&](std::uint64_t attempt) {
        const std::uint64_t now = collections.Of(attempt);
        if (collection == now) return false;
        collection = now;
        if (context.control != nullptr && context.control->promotedBaselineInputs) {
            std::optional<std::vector<PhysicsSandboxInputEvent>> shared = context.control->promotedBaselineInputs();
            if (shared) {
                if (!differsFromBase(*shared)) return false;
                adoptShared(std::move(*shared));
                return true;
            }
        }
        if (!collectedBetter) return false;
        collectedBetter = false;
        promoteBest(collectedIncumbent);
        return true;
    };
    // A size no larger than a collection, or than what other programs left, says nothing about other searches.
    const auto rememberCalibrated = [&] {
        if (!sizedByCollection && calibrationCut == 0u) RememberBatchSize(context.calibrationKey, calibrator->CurrentBatchSize());
    };
    // Several GPUs: this one's candidates, claimed from the shared sequence a block at a time.
    std::uint64_t claimedNext = 0u;
    std::uint64_t claimedEnd = 0u;
    // A graphics card takes as long for one attempt as for some thousands (it drives them side by side, tick after
    // tick), so attempts behind an improvement cost little up to there: the width never goes below it. Known from the
    // batches so far: the quickest one, and the least that an attempt took in any.
    constexpr std::uint32_t leastSpeculativeWidth = 2048u;
    double quickestBatchSeconds = std::numeric_limits<double>::infinity();
    double leastAttemptSeconds = std::numeric_limits<double>::infinity();
    std::uint32_t speculativeWidth = leastSpeculativeWidth;
    std::optional<OrderedCpuAttempt> activeLease;
    std::optional<std::uint64_t> boundEpoch, boundBaseEpoch;
    while (!StopRequested(context.control) &&
           !IterationLimitReached(context.control, iterations)) {
        CheckCancellation(context.control);
        if (externallyOrdered) {
            if (!activeLease) activeLease = context.control->leaseOrderedCpuAttempt();
            if (!activeLease) break;
            iterationIndex = activeLease->id;
            if (resetOrderedJudge || boundEpoch != activeLease->epoch ||
                boundBaseEpoch != activeLease->BaseEpoch() || !session) {
                if (!activeLease->accepted || !activeLease->accepted->orderedReadings)
                    throw std::runtime_error("ordered device did not receive the accepted reference");
                acceptedReadings = activeLease->accepted->orderedReadings;
                configuration.condition = bindReference(acceptedReadings.get());
                configuration.condition->lastImprovementTimeSeconds = activeLease->acceptedAtSeconds;
                // The device scores exactly one row. Do not retain or preload
                // a private device incumbent: Pareto comparisons are made by
                // the coordinator, and non-promotion must still mutate Base.
                configuration.incumbent.reset();
                const DeviceTurn setupTurn(context.control, CandidateBackend(context), true);
                closeSession();
                Require(context.sandbox.RestoreState(branch), "restoring the ordered device branch");
                const auto &inputs = autoPromoteBest ? activeLease->BaseInputs() : originalBaselineInputs;
                Require(context.sandbox.ReplaceInputs(inputs), "binding ordered device mutation inputs");
                mutationBaseline = inputs;
                configuration.maximumBatchSize = 1u;
                // The native session must evaluate its baseline before any
                // mutation dispatch. Prime it with scoring disabled, so the
                // priming run cannot become a private incumbent (including
                // an input-count/Pareto tie against the authoritative best).
                // Flip one ordinary condition constant after initialization;
                // keep the instruction layout and captured branch intact.
                using Opcode = PhysicsSandboxCudaConditionOpcode;
                auto &rules = configuration.condition->instructions;
                const auto gate = static_cast<std::uint32_t>(rules.size());
                rules.push_back({Opcode::Constant});
                rules.push_back({Opcode::LogicalAnd});
                remakeSession(std::nullopt, "binding ordered device scoring reference");
                if (!session) break;
                const auto primed = Require(session->EvaluateBaseline(cancelSubmission),
                                            "initializing an empty ordered device judge");
                if (primed.cancelled) throw SearchCancelled();
                if (primed.bestValid)
                    throw std::runtime_error("ordered device unexpectedly scored its disabled priming run");
                Require(session->UpdateConditionConstants({{gate, 1.0, 0.0, 0.0}}),
                        "enabling ordered candidate scoring");
                rules[gate].x = 1.0;
                evaluatorCalls += primed.evaluatorCalls;
                boundEpoch = activeLease->epoch;
                boundBaseEpoch = activeLease->BaseEpoch();
                resetOrderedJudge = false;
                sessionChanged = true;
            }
        }
        // Several GPUs on one search: another GPU's better run becomes what
        // this one mutates and has to beat. This GPU's own best stays what it
        // reports, so the run is credited to the GPU that found it.
        if (!externallyOrdered && autoPromoteBest && !collections.On() && context.control != nullptr && context.control->promotedBaselineInputs) {
            std::optional<std::vector<PhysicsSandboxInputEvent>> shared =
                    context.control->promotedBaselineInputs();
            if (shared && differsFromBase(*shared)) adoptShared(std::move(*shared));
        }
        if (calibrator && !calibrator->Complete() &&
            iterations - calibrationFrom >= calibrationCandidateBudget &&
            calibrator->CompleteWithBestMeasurement()) {
            ReportCudaBatchSize(context.control,
                                calibrator->CurrentBatchSize());
            ReportCudaCalibrationSelection(*calibrator);
            rememberCalibrated();
            ReportProgress(context.control,
                           SearchProgressStage::Mutations, iterations);
        }
        if (runCap != std::numeric_limits<std::uint32_t>::max() &&
            std::chrono::steady_clock::now() >= runCapUntil) {
            runCap = runCap > std::numeric_limits<std::uint32_t>::max() / 2u ? std::numeric_limits<std::uint32_t>::max()
                                                                            : runCap * 2u;
            runCapUntil = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        }
        // Memory free again since a batch did not fit: larger batches (the
        // session grows in place; looked at every 2 s at most).
        if (memoryCap != std::numeric_limits<std::uint32_t>::max() &&
            (!calibrator || calibrator->Complete()) &&
            std::chrono::steady_clock::now() - memoryCheckedAt >= std::chrono::seconds(2)) {
            memoryCheckedAt = std::chrono::steady_clock::now();
            const std::uint32_t chosen = std::min(calibrator ? calibrator->BestBatchSize() : fixedBatchSize, std::min(sizeCap, runCap));
            const std::optional<std::uint32_t> grown = fittingBatch(chosen, false, true);
            if (grown && *grown > memoryCap + memoryCap / 32u) {
                memoryCap = *grown >= chosen ? std::numeric_limits<std::uint32_t>::max() : *grown;
                diagnostics::Log("gpu: batches of %u fit in the card's memory again (%llu MiB free)", *grown,
                                 static_cast<unsigned long long>(queryLimits().freeMemoryBytes >> 20));
            }
        }
        // Memory free again for a size that the calibration was refused.
        if (calibrationCut != 0u && (!calibrator || calibrator->Complete()) &&
            std::chrono::steady_clock::now() - memoryCheckedAt >= calibrationRetry) {
            memoryCheckedAt = std::chrono::steady_clock::now();
            const std::optional<std::uint32_t> fits = fittingBatch(calibrationCut, true, true);
            const std::uint32_t present = calibrator ? calibrator->BestBatchSize() : std::min(fixedBatchSize, memoryCap);
            if (fits && (*fits >= calibrationCut || *fits / 2u >= std::max(present, 1u))) {
                CudaBatchCalibrator::Settings settings;
                settings.startBatchSize = std::max(present, std::min({calibrationCut, calibrationStart, *fits}));
                diagnostics::Log("gpu calibration: room for batches of %u now: goes on from %u", *fits,
                                 settings.startBatchSize);
                calibrator.emplace(settings);
                calibrationCut = 0u;
                calibrationFrom = iterations;
                memoryCap = std::numeric_limits<std::uint32_t>::max();
                calibrationRetry = std::min(calibrationRetry * 2, std::chrono::seconds(64));
                ReportCudaBatchSize(context.control, calibrator->CurrentBatchSize());
                ReportProgress(context.control, SearchProgressStage::Calibration, iterations);
            }
        }
        while (collections.On() && calibrator && !calibrator->Complete() &&
               calibrator->CurrentBatchSize() > collections.attempts) {
            sizedByCollection = true;
            calibrator->CapacityUnavailable();
            ReportCudaBatchSize(context.control, calibrator->CurrentBatchSize());
            if (calibrator->Complete()) ReportProgress(context.control, SearchProgressStage::Mutations, iterations);
        }
        std::uint32_t batchSize = calibrator
                ? calibrator->CurrentBatchSize()
                : fixedBatchSize;
        if (context.control != nullptr && context.control->iterationLimit)
            batchSize = static_cast<std::uint32_t>(std::min<std::uint64_t>(
                    batchSize, *context.control->iterationLimit - iterations));
        if (!calibrator || calibrator->Complete()) batchSize = std::min({batchSize, sizeCap, memoryCap, runCap});
        if (externallyOrdered) batchSize = 1u;
        else if (orderedReference) batchSize = std::min(batchSize, speculativeWidth);
        if (segmentSchedule) {
            const std::optional<std::uint64_t> improvedAt = externallyOrdered
                    ? activeLease->accepted->winningIterationIndex
                    : best.source == SearchWinnerSource::Mutation ? best.iterationIndex : std::nullopt;
            const std::uint64_t since = AttemptsSinceImprovement(iterationIndex, improvedAt, firstIteration);
            const std::uint32_t changed = segmentSchedule->ChangedSegments(since);
            if (changed != configuration.changedSegmentCount) {
                configuration.changedSegmentCount = changed;
                Require(session->UpdateChangedSegmentCount(changed), "updating the number of changed segments");
            }
            // (a batch changes one number of segments)
            batchSize = static_cast<std::uint32_t>(
                    std::min<std::uint64_t>(batchSize, segmentSchedule->AttemptsAtThisCount(since)));
        }
        {
            const CudaCalibrationSafetyDecision decision =
                    calibrationSafety.Evaluate(
                            batchSize,
                            sessionCapacity,
                            queryBatchLimits());
            if (!decision.safe && remembered && !calibrator) {
                // (no longer fits, e.g. less memory free: calibrated again)
                diagnostics::Log("gpu calibration: the size calibrated before no longer fits (%s): calibrating again",
                                 decision.reason.c_str());
                RememberBatchSize(context.calibrationKey, std::nullopt);
                calibrator.emplace(CudaBatchCalibrator::Settings{});
                ReportProgress(context.control, SearchProgressStage::Calibration, iterations);
                continue;
            }
            if (!decision.safe && (!calibrator || calibrator->Complete()) &&
                memoryRanOut(batchSize, decision.reason)) {
                if (calibrator) {
                    fixedBatchSize = calibrator->CurrentBatchSize();
                    calibrator.reset();
                }
                continue;
            }
            if (!decision.safe) {
                if (!calibrator)
                    throw std::runtime_error("Manual GPU batch rejected before allocation/dispatch (" +
                            std::to_string(batchSize) + " samples): " + decision.reason +
                            "; lower the attempts at once, shorten the horizon, or search on the CPU");
                ReportRejectedCudaCalibrationBatch(
                        batchSize, decision);
                if (calibrator->Complete()) {
                    throw std::runtime_error(
                            "the selected GPU calibration batch is no "
                            "longer inside verified safe limits: " +
                            decision.reason);
                }
                if (batchSize == 1u) {
                    throw std::runtime_error(
                            "no GPU calibration batch is inside "
                            "verified safe limits: " +
                            decision.reason);
                }
                calibrationCut = std::max(calibrationCut, batchSize);
                calibrator->RejectUnsafeCurrent();
                ReportCudaBatchSize(
                        context.control,
                        calibrator->CurrentBatchSize());
                if (calibrator->Complete()) {
                    ReportCudaCalibrationSelection(
                            *calibrator);
                    rememberCalibrated();
                    ReportProgress(
                            context.control,
                            SearchProgressStage::Mutations,
                            iterations);
                }
                continue;
            }
        }
        if (batchSize > sessionCapacity) {
            attempting();
            PhysicsSandboxResult<std::uint32_t> reserved =
                    session->ReserveBatchCapacity(batchSize);
            if (!reserved && remembered && !calibrator &&
                reserved.Error().code == PhysicsSandboxErrorCode::AllocationFailed) {
                diagnostics::Log("gpu calibration: the size calibrated before no longer fits: calibrating again");
                RememberBatchSize(context.calibrationKey, std::nullopt);
                calibrator.emplace(CudaBatchCalibrator::Settings{});
                ReportProgress(context.control, SearchProgressStage::Calibration, iterations);
                continue;
            }
            if (!reserved && reserved.Error().code == PhysicsSandboxErrorCode::AllocationFailed &&
                (!calibrator || calibrator->Complete()) &&
                memoryRanOut(batchSize, reserved.Error().diagnostic)) {
                if (calibrator) {
                    fixedBatchSize = calibrator->CurrentBatchSize();
                    calibrator.reset();
                }
                continue;
            }
            if (!reserved) {
                if (!calibrator ||
                    calibrator->Complete() ||
                    reserved.Error().code !=
                            PhysicsSandboxErrorCode::AllocationFailed) {
                    std::string message =
                            "reserving calibrated GPU batch capacity failed";
                    if (!reserved.Error().diagnostic.empty()) {
                        message += ": " + reserved.Error().diagnostic;
                    }
                    throw std::runtime_error(std::move(message));
                }
                calibrationCut = std::max(calibrationCut, batchSize);
                calibrator->CapacityUnavailable();
                ReportCudaBatchSize(
                        context.control,
                        calibrator->CurrentBatchSize());
                if (calibrator->Complete()) {
                    ReportCudaCalibrationSelection(
                            *calibrator);
                    rememberCalibrated();
                    ReportProgress(
                            context.control,
                            SearchProgressStage::Mutations,
                            iterations);
                }
                continue;
            }
            sessionCapacity = reserved.Value();
            refusedInARow = 0u;
            freeBeforeAttempt = 0u;
            sessionChanged = true;
        }
        if (context.control != nullptr &&
            context.control->iterationLimit) {
            batchSize = static_cast<std::uint32_t>(
                    std::min<std::uint64_t>(
                            batchSize,
                            *context.control->iterationLimit -
                                    iterations));
        }
        if (context.control != nullptr && context.control->claimIterations) {
            // a block of batches at a time, taken in order
            if (collections.On() ? claimedNext == claimedEnd : claimedEnd - claimedNext < batchSize) {
                constexpr std::uint64_t batchesClaimed = 64u;
                claimedNext = context.control->claimIterations(
                        static_cast<std::uint32_t>(std::min<std::uint64_t>(
                                std::uint64_t{batchSize} * batchesClaimed,
                                std::numeric_limits<std::uint32_t>::max())));
                claimedEnd = claimedNext + std::min<std::uint64_t>(std::uint64_t{batchSize} * batchesClaimed,
                                                                   std::numeric_limits<std::uint32_t>::max());
            }
            iterationIndex = claimedNext;
            if (collections.On())
                batchSize = static_cast<std::uint32_t>(std::min<std::uint64_t>(batchSize, claimedEnd - claimedNext));
            else claimedNext += batchSize;
        }
        if (collections.On() && !externallyOrdered) {
            if (enterCollection(iterationIndex)) continue;   // (sized again for the new session)
            batchSize = static_cast<std::uint32_t>(std::min(std::uint64_t{batchSize}, collections.Left(iterationIndex)));
            if (context.control != nullptr && context.control->claimIterations) claimedNext += batchSize;
        }
        const bool exhaustsSequence =
                batchSize != 0u &&
                iterationIndex >
                        std::numeric_limits<std::uint64_t>::max() -
                                (batchSize - 1u);
        if (exhaustsSequence) {
            batchSize = static_cast<std::uint32_t>(
                    std::numeric_limits<std::uint64_t>::max() -
                    iterationIndex + 1u);
        }
        // its turn on the device, shared with the other tabs' searches
        DeviceTurn turn(context.control, CandidateBackend(context));
        if (!turn.taken()) break;
        const auto batchStarted = std::chrono::steady_clock::now();
        BeginIteration(context.control);
        PhysicsSandboxResult<PhysicsSandboxCudaSearchBatch> ran =
                session->RunBatch(iterationIndex, batchSize, cancelSubmission);
        if (!ran && IsOutOfMemory(ran.Error())) {
            turn.release();
            if (calibrator) {
                fixedBatchSize = calibrator->CurrentBatchSize();
                calibrator.reset();
            }
            if (recoverSession(batchSize, ran.Error().diagnostic)) {
                // (attempts claimed from a shared sequence: this batch's again)
                if (context.control != nullptr && context.control->claimIterations) claimedNext = iterationIndex;
                continue;
            }
        }
        PhysicsSandboxCudaSearchBatch batch = Require(std::move(ran), "executing GPU search batch");
        refusedInARow = 0u;
        freeBeforeAttempt = 0u;
        const auto batchElapsed =
                std::chrono::steady_clock::now() - batchStarted;
        turn.release();
        ReportCudaBatchProfile(
                "mutations", batch, timelineTickCount, batchElapsed);
        // (a size calibration is still measuring: one over the budget is
        // unsafe, as one over the memory's limits)
        const bool overWatchdog = watchdog && !batch.cancelled &&
                batch.metrics.longestLaunchMilliseconds > launchBudgetMs;
        if (watchdog && (!calibrator || calibrator->Complete()) && !batch.cancelled) {
            const double longest = batch.metrics.longestLaunchMilliseconds;
            if (shrunkFrom != 0u && batch.candidateCount < shrunkFrom && longest > shrunkFromMs * 0.85) {
                // halving no longer shortened it: one candidate's timeline is
                // what takes the time; the larger size costs nothing more
                shrinkingHelps = false;
                sizeCap = shrunkFrom;
                shrunkFrom = 0u;
                diagnostics::Log("gpu: one candidate's timeline takes ~%.0f ms on this card: batches of %u", longest,
                                 sizeCap);
            } else if (longest > launchBudgetMs && batch.candidateCount > 1u && shrinkingHelps) {
                shrunkFrom = batch.candidateCount;
                shrunkFromMs = longest;
                sizeCap = std::max(1u, batch.candidateCount / 2u);
                diagnostics::Log("gpu: a batch of %u held the card %.0f ms at once (display watchdog; %s): "
                                 "batches of %u from now on",
                                 batch.candidateCount, longest, batch.metrics.longestLaunch.c_str(), sizeCap);
            } else if (longest < launchBudgetMs * 0.7 && batch.candidateCount >= sizeCap &&
                       sizeCap <= std::numeric_limits<std::uint32_t>::max() / 2u) {
                shrunkFrom = 0u;
                sizeCap *= 2u;
            }
        }
        std::optional<CudaCalibrationSafetyDecision>
                executedCalibrationSafety;
        {
            calibrationSafety.Observe(
                    CudaCalibrationProfile(
                            batch, sessionCapacity));
            sessionBytes = batch.metrics.residentDeviceBytes;
            releasableBytes = batch.metrics.releasableBytes;
            if (calibrator && !calibrator->Complete()) {
                executedCalibrationSafety =
                        calibrationSafety.Evaluate(
                                batch.candidateCount,
                                sessionCapacity,
                                queryBatchLimits());
            }
        }
        if (batch.cancelled) {
            throw SearchCancelled();
        }
        const std::uint32_t admitted = orderedReference ? batch.admittedCandidateCount : batch.candidateCount;
        if (orderedReference &&
            (admitted == 0u || admitted > batchSize ||
             (batch.bestChanged ? batch.bestCandidateId != iterationIndex + admitted - 1u
                                : admitted != batchSize))) {
            throw std::runtime_error("The GPU search returned an invalid admission prefix.");
        }
        // Physical evaluator work can include the stale suffix; iterations
        // and IDs count only attempts that were actually admitted.
        iterations += admitted;
        if (batch.metrics.simulationLaunches != 0u && batch.metrics.longestLaunchMilliseconds > 0.0) ++deviceBatches;
        evaluatorCalls += batch.evaluatorCalls;
        totalMutationCount += batch.totalMutationCount;
        mutationImprovementCount +=
                batch.mutationImprovementCount;
        if (externallyOrdered) {
            std::optional<SearchLiveUpdate> row;
            if (batch.bestChanged && batch.bestValid) {
            baselineToBeat = false;
            if (orderedReference) orderedBest = nativeIncumbent(batch);
                if (!batch.bestIsMutation || batch.bestCandidateId != activeLease->id)
                    throw std::runtime_error("ordered GPU returned a different candidate");
                adoptBest(batch);
                best.mutationCount = EffectiveInputChangeCount(originalBaselineInputs, best.inputs);
                row = orderedSample(batch, activeLease->id);
                // The native judge retains valid batches as its best. A row
                // can be valid but never admitted (e.g. incomparable Custom),
                // so clear that device-level preference before the next row.
                resetOrderedJudge = true;
                lastImprovementElapsed = std::chrono::steady_clock::now() - started;
            }
            context.control->attemptCompleted(activeLease->id, std::move(row));
            activeLease.reset();
            reportLive(false);
            continue;
        }
        if (collections.On() && batch.mutationImprovementCount != 0u && batch.bestValid) {
            collectedBetter = true;
            if (orderedReference) collectedIncumbent = nativeIncumbent(batch);
        }
        const bool promote =
                autoPromoteBest && !collections.On() &&
                batch.mutationImprovementCount != 0u &&
                batch.bestValid;
        if (segmentEscalation) {
            segmentEscalation->RecordBatch(batch.mutationImprovementCount != 0u);
            configuration.changedSegmentCount = segmentEscalation->ChangedSegmentCount();
            if (!promote) {
                Require(session->UpdateChangedSegmentCount(configuration.changedSegmentCount),
                        "updating GPU segment escalation");
            }
        }
        if (batch.bestChanged && batch.bestValid) {
            adoptBest(batch);
            best.mutationCount = EffectiveInputChangeCount(
                    originalBaselineInputs, best.inputs);
            if (orderedReference) {
                acceptedReadings = nativeReadingsOf(batch);
                auto bound = bindReference(acceptedReadings.get());
                using Opcode = PhysicsSandboxCudaConditionOpcode;
                const auto &old = configuration.condition->instructions;
                if (bound.instructions.size() != old.size())
                    throw std::runtime_error("The competitive condition changed its instruction layout.");
                std::vector<PhysicsSandboxCudaConditionConstantUpdate> updates;
                for (std::size_t index = 0u; index < old.size(); ++index) {
                    const auto &a = old[index];
                    const auto &b = bound.instructions[index];
                    if (a.opcode != b.opcode || a.value != b.value)
                        throw std::runtime_error("The competitive condition changed its instruction type.");
                    if (a.opcode == Opcode::Constant || a.opcode == Opcode::ConstantVector) {
                        updates.push_back({static_cast<std::uint32_t>(index), b.x, b.y, b.z});
                    } else if (a.x != b.x || a.y != b.y || a.z != b.z) {
                        throw std::runtime_error("The competitive condition changed a non-constant instruction.");
                    }
                }
                if (!promote) {
                    const DeviceTurn updateTurn(context.control, CandidateBackend(context), true);
                    Require(session->UpdateConditionConstants(updates), "updating accepted car reference");
                }
                configuration.condition = std::move(bound);
            }
        }
        if (orderedReference) {
            // Shorten speculation when the first improvement was early, as far as that saves time;
            // double it gradually during stretches with no better candidate.
            const double seconds = std::chrono::duration<double>(batchElapsed).count();
            quickestBatchSeconds = std::min(quickestBatchSeconds, seconds);
            leastAttemptSeconds = std::min(leastAttemptSeconds, seconds / batchSize);
            const std::uint64_t noQuicker = leastAttemptSeconds > 0.0
                    ? static_cast<std::uint64_t>(std::min(quickestBatchSeconds / leastAttemptSeconds, 1048576.0)) : 0u;
            const std::uint64_t nextWidth = batch.bestChanged
                    ? 2ull * admitted : 2ull * speculativeWidth;
            speculativeWidth = static_cast<std::uint32_t>(
                    std::clamp<std::uint64_t>(nextWidth, std::max<std::uint64_t>(noQuicker, leastSpeculativeWidth),
                                              std::numeric_limits<std::uint32_t>::max()));
        }
        if (configuration.condition &&
            batch.mutationImprovementCount != 0u) {
            configuration.condition->lastImprovementTimeSeconds =
                    std::chrono::duration<double>(
                            std::chrono::system_clock::now()
                                    .time_since_epoch())
                            .count();
            if (!promote) {
                Require(session->UpdateConditionTimes(
                                configuration.condition
                                        ->lastImprovementTimeSeconds,
                                configuration.condition
                                        ->lastRestartTimeSeconds),
                        "updating GPU condition times");
            }
        }
        if (calibrator && !calibrator->Complete() && overWatchdog && batch.candidateCount > 1u) {
            diagnostics::Log("gpu calibration: %u candidates ran over %.0f ms (display watchdog): smaller",
                             batch.candidateCount, launchBudgetMs);
            calibrator->RejectUnsafeCurrent();
            ReportCudaBatchSize(context.control, calibrator->CurrentBatchSize());
            if (calibrator->Complete()) {
                ReportCudaCalibrationSelection(*calibrator);
                rememberCalibrated();
                ReportProgress(context.control, SearchProgressStage::Mutations, iterations);
            }
        } else if (calibrator && !calibrator->Complete()) {
            if (executedCalibrationSafety &&
                !executedCalibrationSafety->safe) {
                ReportRejectedCudaCalibrationBatch(
                        batch.candidateCount,
                        *executedCalibrationSafety);
                if (batch.candidateCount == 1u) {
                    throw std::runtime_error(
                            "the minimum GPU calibration batch "
                            "exceeded verified safe limits: " +
                            executedCalibrationSafety->reason);
                }
                calibrator->RejectUnsafeCurrent();
            } else {
                const auto calibrationElapsed = batchElapsed;
                // a new best's state capture runs one candidate again: not the batch size's cost
                const auto capture = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                        std::chrono::duration<double, std::milli>(
                                std::isfinite(batch.metrics.winnerStateCaptureKernelMilliseconds)
                                        ? batch.metrics.winnerStateCaptureKernelMilliseconds
                                        : 0.0));
                calibrator->Observe(
                        batch.candidateCount,
                        capture < calibrationElapsed ? calibrationElapsed - capture : calibrationElapsed,
                        batch.metrics.aroundWallsReruns != 0u ? CudaBatchCalibrator::Disturbance::Certain
                        : sessionChanged                     ? CudaBatchCalibrator::Disturbance::Possible
                                                             : CudaBatchCalibrator::Disturbance::None);
                if (calibrator->Confirming()) {   // chosen: the search proper from here
                    ReportCudaCalibrationSelection(*calibrator);
                    rememberCalibrated();
                    ReportProgress(context.control, SearchProgressStage::Mutations, iterations);
                }
            }
            if (calibrator->Complete() &&
                !calibrator->HasReliableMeasurement()) {
                throw std::runtime_error(
                        "GPU calibration could not obtain a "
                        "repeatable throughput measurement");
            }
            ReportCudaBatchSize(
                    context.control, calibrator->CurrentBatchSize());
            if (!calibrator->Complete() && !calibrator->Confirming() && calibrator->HasReliableMeasurement() && !sizedByCollection && calibrationCut == 0u)
                RememberBatchStart(context.calibrationKey, calibrator->BestBatchSize());
            if (calibrator->Complete()) {
                ReportCudaCalibrationSelection(*calibrator);
                rememberCalibrated();
                ReportProgress(
                        context.control,
                        SearchProgressStage::Mutations,
                        iterations);
            }
        }
        sessionChanged = false;
        if (promote) {
            promoteBest(orderedReference ? std::optional(nativeIncumbent(batch)) : std::nullopt);
        }
        if (batch.mutationImprovementCount != 0u) {
            lastImprovementElapsed =
                    std::chrono::steady_clock::now() - started;
        }
        reportLive(batch.mutationImprovementCount != 0u);
        if (orderedReference
                ? admitted > std::numeric_limits<std::uint64_t>::max() - iterationIndex
                : exhaustsSequence) {
            throw std::overflow_error("iteration sequence exhausted");
        }
        iterationIndex += orderedReference ? admitted : batchSize;
    }

    CheckCancellation(context.control);
    reportLive(true);
    if (!best.evaluation || !best.snapshot) {
        throw NoEligibleEvaluation(AttemptWindowCounts{iterations, evaluatorCalls, totalMutationCount});
    }
    if (!SameState(best.snapshot->View(), best.view)) {
        throw std::runtime_error(
                "resolved GPU global best does not match its captured state");
    }
    const bool mutationWon =
            best.source == SearchWinnerSource::Mutation;
    if (mutationWon != (mutationImprovementCount > 0u)) {
        throw std::runtime_error(
                "GPU mutation winner and improvement count are inconsistent");
    }
    return SearchResult{
            best.source,
            best.iterationIndex,
            best.mutationCount,
            best.evaluation->score,
            best.evaluation->timeMs,
            best.evaluation->description,
            best.view,
            std::move(best.inputs),
            {},
            iterations,
            evaluatorCalls,
            mutationImprovementCount,
            totalMutationCount,
            std::chrono::steady_clock::now() - started,
            lastImprovementElapsed,
            *best.snapshot,
            best.evaluation->objectiveScores,
            best.evaluation->metricValues,
            best.clock, deviceBatches};
}
#endif

}  // namespace

OptionSettings DefaultBasicBruteForceOptionSettings() {
    // each improvement becomes what the search builds on
    return {{"autoPromoteBest", "true"}, {"collectAttempts", "0"}};
}

std::optional<std::string> ValidateBasicBruteForceOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto keyError = ValidateOptionSettingKeys(
                settings, DefaultBasicBruteForceOptionSettings())) {
        return keyError;
    }
    if (!ParseBoolean(settings.at("autoPromoteBest"))) {
        return kUnreadableSetting;
    }
    if (!ParseCollectAttempts(settings)) return CollectAttemptsError();
    if (tickDurationMs == 0u) {
        return "the tick length is 0";
    }
    return std::nullopt;
}

std::unique_ptr<SearchAlgorithm> CreateBasicBruteForceSearch(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto error =
                ValidateBasicBruteForceOptionSettings(settings, tickDurationMs)) {
        throw std::invalid_argument(*error);
    }
    return std::make_unique<BasicBruteForceSearch>(
            *ParseBoolean(settings.at("autoPromoteBest")), *ParseCollectAttempts(settings));
}

BasicBruteForceSearch::BasicBruteForceSearch(bool autoPromoteBest, std::uint64_t collectAttempts)
    : autoPromoteBest_(autoPromoteBest), collectAttempts_(collectAttempts) {}

BasicBruteForceSearch::BasicBruteForceSearch(TreeSearchSettings treeSettings)
    : autoPromoteBest_(true), treeSettings_(std::move(treeSettings)) {}

SearchResult BasicBruteForceSearch::Run(
        const SearchExecutionContext &context) const {
    const auto started = std::chrono::steady_clock::now();
    const bool referenceState = context.condition && context.condition->UsesLastImprovementState();
    if (referenceState && context.control &&
        (context.control->claimIterations || context.control->iterationIndexStride != 1u)) {
        throw std::invalid_argument("Last-improvement car fields need one ordered local candidate sequence.");
    }
    if (context.condition && context.condition->WindowsUseAttemptContext() && context.control &&
        context.control->iterationIndexStride!=1u && !context.control->claimIterations &&
        (CandidateBackend(context)==forevervalidator::SimulationBackend::Cuda ||
         CandidateBackend(context)==forevervalidator::SimulationBackend::Hip))
        throw std::invalid_argument("This GPU needs a contiguous or allocated share for attempt-local windows.");
    if (treeSettings_ && !referenceState &&
        CandidateBackend(context) != forevervalidator::SimulationBackend::Cuda &&
        CandidateBackend(context) != forevervalidator::SimulationBackend::Hip) {
        throw std::invalid_argument("GPU segment search requires CUDA or HIP");
    }
    // Segment attempts on a graphics card always start from the best run.
    // With the last improvement's car every engine must make the same
    // attempts, so there the setting decides on all of them.
    const bool autoPromoteBest = treeSettings_ && referenceState
            ? treeSettings_->autoPromoteBest : autoPromoteBest_;
    // (only where the setting is on: a graphics card's segment attempts
    // with it off build on each new best at once, as ever)
    const AttemptCollections collections{
            treeSettings_ ? (treeSettings_->autoPromoteBest ? treeSettings_->collectAttempts : 0u)
                          : (autoPromoteBest_ ? collectAttempts_ : 0u)};
    if (context.tickDurationMs == 0u) {
        throw std::invalid_argument(
                "tick duration must be greater than zero");
    }

    const std::int64_t earliestMutationTimeMs = std::max<std::int64_t>(
            context.control != nullptr && context.control->iterationLimit == 0u ? context.tickDurationMs : 0u,
            std::min(
            context.mutator.EarliestMutationTimeMs(),
            static_cast<std::int64_t>(context.simulationHorizonMs)));
    if (earliestMutationTimeMs <
                static_cast<std::int64_t>(context.tickDurationMs) ||
        earliestMutationTimeMs % context.tickDurationMs != 0) {
        throw std::invalid_argument(
                "modifier pipeline must begin on or after the first whole "
                "tick");
    }
    CheckCancellation(context.control);
    PhysicsSandboxStateView current = Require(
            context.sandbox.ReadState(), "reading initial sandbox state");
    EvaluationPlan evaluationPlan = context.evaluator.Plan(
            context.simulationHorizonMs,
            earliestMutationTimeMs,
            context.tickDurationMs);
    if (context.control != nullptr &&
        context.control->evaluationEndTimeLimitMs) {
        evaluationPlan.endTimeMs = std::min(
                evaluationPlan.endTimeMs,
                *context.control->evaluationEndTimeLimitMs);
    }
    if (evaluationPlan.startTimeMs < context.tickDurationMs ||
        evaluationPlan.endTimeMs < evaluationPlan.startTimeMs ||
        evaluationPlan.endTimeMs > context.simulationHorizonMs ||
        evaluationPlan.startTimeMs % context.tickDurationMs != 0 ||
        evaluationPlan.endTimeMs % context.tickDurationMs != 0) {
        throw std::invalid_argument(
                "evaluation target returned an invalid observation plan: "
                "mutation=" +
                std::to_string(earliestMutationTimeMs) +
                " start=" +
                std::to_string(evaluationPlan.startTimeMs) +
                " end=" +
                std::to_string(evaluationPlan.endTimeMs) +
                " Simulation horizon=" +
                std::to_string(context.simulationHorizonMs));
    }

    const bool windowed = context.condition != nullptr && context.condition->HasWindows();
    const bool temporalCondition = context.condition && context.condition->HasTemporalPredicates();
    const bool conditionTimeline = windowed || temporalCondition;
    const bool attemptLocalWindows = windowed && context.condition->WindowsUseAttemptContext();
    std::int64_t branchStartMs = std::min(earliestMutationTimeMs, evaluationPlan.startTimeMs);
    if (attemptLocalWindows || temporalCondition) {
        branchStartMs = std::min(branchStartMs, context.condition->FirstWindowTickMs(context.tickDurationMs));
    }
    if (temporalCondition) {
        branchStartMs = std::min(branchStartMs,
                context.condition->FirstTemporalScoringTickMs(evaluationPlan.startTimeMs, context.tickDurationMs));
    }
    const auto branchTimeMs = static_cast<std::uint64_t>(branchStartMs - context.tickDurationMs);
    // Only context-independent window verdicts can be judged once and
    // shared by all attempts. Otherwise start before the first window tick.
    ConditionWindowState prefixWindows;
    current = windowed && !attemptLocalWindows && !temporalCondition
            ? AdvanceWatching(context.sandbox, current, branchTimeMs, context.control, *context.condition, prefixWindows)
            : AdvanceTo(context.sandbox,
                                   current.timeMs,
                                   branchTimeMs,
                                   context.tickDurationMs,
                                   context.control);
    if (current.raceGivenUp) {
        throw std::invalid_argument("a script of the map ends the base run before the passes change anything (by " +
                                    std::to_string(branchTimeMs) + " ms): no attempt can score");
    }
    if (prefixWindows.failed) {
        throw std::invalid_argument("the base already breaks an always rule of the conditions before the passes change "
                                    "anything (by " + std::to_string(branchTimeMs) + " ms): no attempt can meet it");
    }

    const std::vector<PhysicsSandboxInputEvent> baselineInputs = Require(
            context.sandbox.ReadInputs(), "reading baseline inputs");
    const auto mayPrune = [stunts = current.stuntsScore.has_value()](const std::vector<PhysicsSandboxInputEvent> &inputs) {
        return !stunts && std::none_of(inputs.begin(), inputs.end(), [](const auto &event) {
            return event.action == PhysicsSandboxInputAction::SteerLeft ||
                    event.action == PhysicsSandboxInputAction::SteerRight;
        });
    };
    bool pruneRedundantAnalogInsertions = mayPrune(baselineInputs);
    const PhysicsSandboxState branch = Require(
            context.sandbox.CaptureState(), "capturing branch state");

#if FOREVERVALIDATOR_HAS_CUDA || FOREVERVALIDATOR_HAS_HIP
    if (IsGpuSimulationBackend(CandidateBackend(context)) &&
        context.cudaEvaluator != nullptr) {
        return RunGpuBasicBruteForce(
                context,
                evaluationPlan,
                // Device-side qualification starts before the first
                // attempt-dependent window, even on unmodified inputs.
                branchStartMs,
                branch,
                baselineInputs,
                autoPromoteBest,
                collections,
                treeSettings_ ? &*treeSettings_ : nullptr,
                started,
                prefixWindows.met);
    }
#endif

    const std::uint64_t preEvaluationTimeMs =
            static_cast<std::uint64_t>(evaluationPlan.startTimeMs) -
            context.tickDurationMs;
    const std::uint64_t evaluationTicks =
            static_cast<std::uint64_t>(
                    (evaluationPlan.endTimeMs - evaluationPlan.startTimeMs) /
                    context.tickDurationMs) +
            1u;

    BestIteration best;
    std::uint64_t iterations = 0u;
    std::uint64_t evaluatorCalls = 0u;
    std::uint64_t mutationImprovementCount = 0u;
    std::uint64_t totalMutationCount = 0u;
    std::optional<std::chrono::steady_clock::duration>
            lastImprovementElapsed;
    double lastImprovementTimeSeconds = context.searchStartedTimeSeconds;
    auto lastLiveReport = started - std::chrono::milliseconds(100);
    const auto reportLive = [&](bool force) {
        const auto now = std::chrono::steady_clock::now();
        if (!force && now - lastLiveReport < std::chrono::milliseconds(100)) {
            return;
        }
        ReportLive(context.control,
                   best,
                   iterations,
                   evaluatorCalls,
                   mutationImprovementCount,
                   totalMutationCount,
                   now - started,
                   lastImprovementElapsed);
        lastLiveReport = now;
    };

    // Where the attempt being run starts: the branch, or later on the way
    // the unchanged inputs share with it (segment attempts).
    std::uint64_t attemptStartMs = branchTimeMs;
    const bool leasing = context.control && context.control->leaseOrderedCpuAttempt;
    std::optional<OrderedCpuAttempt> lease = context.control ? context.control->verifyOrderedAttempt : std::nullopt;
    // An attempt whose start is the unchanged inputs' run up to attemptStartMs
    // reads that run's states until there. Its own state is needed at one of
    // them when it improves there: then it runs again from the branch.
    std::optional<UnchangedRun> unchangedRun;
    // Otherwise nothing reads the time but the improvements' own.
    const bool readsClock = conditionTimeline ||
            (context.condition != nullptr && context.condition->UsesSearchClock()) ||
            context.evaluator.UsesSearchClock() ||
            (context.control != nullptr &&
             (context.control->recordWindowClock || context.control->verifyWindowClock));
    const bool compareAtEnd = context.evaluator.CompareAtEndOnly();
    const bool recordsContactChecks = context.evaluator.ReadsContactChecks();
    bool sharesUnchangedRun = false;
    bool needsWholeRun = false;
    // Most attempts improve nothing. Where that can be told from the car's
    // drive, their ticks run back to back, many times faster to look at than
    // a state after each. One that improves runs again in full.
    const bool mayRunTogether = context.sandbox.Backend() == forevervalidator::SimulationBackend::OptimizedCpu &&
            !context.evaluator.UsesSearchClock() &&
            (context.condition == nullptr ||
             (context.condition->ReadsDriveOnly() && !context.condition->UsesSearchClock())) &&
            (context.control == nullptr ||
             ((!context.control->attemptCompleted || context.control->mayBecomeBest) &&
              !context.control->recordWindowClock && !context.control->verifyWindowClock &&
              !context.control->verifyOrderedAttempt));
    const bool mayOnlyDrive = mayRunTogether && context.evaluator.ReadsDriveOnly();
    // Where contact checks are read, only the ticks that pass without them do.
    const bool mayPassTogether = mayRunTogether && recordsContactChecks && context.evaluator.PassesOnDriveOnly() &&
            !windowed && !referenceState && !compareAtEnd;
    forevervalidator::experimental::PhysicsSandboxTicks drivenTicks;
    drivenTicks.KeepCarCondition(context.evaluator.ReadsCarCondition() ||
                                 (context.condition != nullptr && context.condition->ReadsCarCondition()));
    drivenTicks.KeepWheelShapes(context.evaluator.ReadsWheelShapes() ||
                                (context.condition != nullptr && context.condition->ReadsWheelShapes()));
    // The last attempt as attemptCompleted got it, for a repeat of it.
    bool keepsCompleted = false;
    MissedTicks missedTicks;
    std::optional<SearchLiveUpdate> lastCompleted;
    const auto evaluateTimeline = [&](SearchWinnerSource source,
                                      std::optional<std::uint64_t> iterationIndex,
                                      std::size_t mutationCount,
                                      std::size_t inputCount) {
        bool improved = false;
        const std::uint64_t evaluatorCallsBefore = evaluatorCalls;
        const auto *const accepted = source == SearchWinnerSource::Mutation && referenceState && !lease
                ? (best.evaluation ? &best.view : nullptr) : nullptr;
        const double acceptedAt = lease ? lease->acceptedAtSeconds : lastImprovementTimeSeconds;
        auto evidence=context.control && context.control->recordWindowClock ?
            std::make_shared<WindowClockEvidence>() : nullptr;
        const auto conditionContextAt = [&](std::uint32_t tick,double now) {
            ConditionExecutionContext at{
                    source == SearchWinnerSource::Baseline
                            ? (context.control ? context.control->verifyWindowOrdinal.value_or(0u) : 0u)
                            : iterationIndex.value_or(0u) + 1u,
                    referenceState ? acceptedAt : lastImprovementTimeSeconds,
                    context.searchStartedTimeSeconds, now, accepted,
                    referenceState && source == SearchWinnerSource::Baseline};
            if (referenceState && lease) {
                at.lastImprovementNativeReadings = lease->accepted->orderedReadings;
                if (!at.lastImprovementNativeReadings)
                    at.lastImprovementState = &lease->accepted->bestState;
            }
            if (context.control && context.control->verifyWindowClock)
                context.control->verifyWindowClock->apply(tick,at);
            if (evidence) evidence->record(tick,at);
            return at;
        };
        const auto nowSeconds = [] {
            return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        };
        const std::function<ConditionExecutionContext(std::uint32_t)> attemptClock = attemptLocalWindows
                ? std::function<ConditionExecutionContext(std::uint32_t)>{[&](auto tick) { return conditionContextAt(tick,nowSeconds()); }}
                : nullptr;
        // windowed rules: the run's best waits for them to be met (pending),
        // and the run goes on to the last window's end
        ConditionWindowState windows = prefixWindows;
        std::optional<BestIteration> pending;
        // (of an attempt that has to run again to become the best, only its sample)
        std::optional<EvaluationSample> pendingSample;
        const auto incumbent = [&]() -> const std::optional<EvaluationSample> & {
            return pendingSample ? pendingSample : pending ? pending->evaluation : best.evaluation;
        };
        const auto incumbentInputCount = [&] {
            return pendingSample ? inputCount : pending ? pending->inputs.size() : best.inputs.size();
        };
        // The attempt until here, unless it can be shown to end before.
        const bool needsNoContactChecks = mayRunTogether && recordsContactChecks && !needsWholeRun &&
                source == SearchWinnerSource::Mutation && best.evaluation && !referenceState && !compareAtEnd &&
                context.evaluator.ReadsDriveOnlyAgainst(*best.evaluation);
        const bool onlyDrives = needsNoContactChecks ||
                (mayOnlyDrive && !needsWholeRun && source == SearchWinnerSource::Mutation &&
                 best.evaluation.has_value());
        FinishTimesSought finishTimes(context.sandbox);
        if (onlyDrives) finishTimes.SeekBetter(context.evaluator, *best.evaluation, !windowed && !referenceState);
        std::uint64_t drivesUntilMs = static_cast<std::uint64_t>(evaluationPlan.endTimeMs);
        if (onlyDrives && windowed) {
            drivesUntilMs = std::max(drivesUntilMs, std::min<std::uint64_t>(
                    static_cast<std::uint64_t>(context.condition->WindowsEndMs()), context.simulationHorizonMs));
        } else if ((onlyDrives || (mayPassTogether && source == SearchWinnerSource::Mutation && best.evaluation)) &&
                   !referenceState) {
            if (const std::optional<double> latest = context.evaluator.LatestImprovingTimeMs(*best.evaluation)) {
                const double latestMs = std::ceil(*latest / context.tickDurationMs) * context.tickDurationMs;
                if (latestMs < static_cast<double>(drivesUntilMs))
                    drivesUntilMs = static_cast<std::uint64_t>(std::max(latestMs, 0.0));
            }
        }
        std::size_t drivenTick = 0u, drivenTickCount = 0u;
        // (many attempts fail an always rule early)
        std::size_t ticksAtOnce = windowed ? kTicksAtOnce / 4u : kTicksAtOnce;
        std::unique_ptr<IterationEvaluationSession> session =
                context.evaluator.CreateSession();
        if (onlyDrives) session->SeekBetterThan(*best.evaluation);
        // The last two ticks' states, of the sandbox or of the shared run.
        std::optional<PhysicsSandboxStateView> ownStates[2];
        std::size_t ownState = 0u;
        const auto isShared = [&](std::uint64_t timeMs) {
            return sharesUnchangedRun && timeMs <= attemptStartMs;
        };
        bool isRecording = false;
        const auto record = [&](bool on) {
            if (!recordsContactChecks || needsNoContactChecks || on == isRecording) return;
            context.sandbox.SetRecordContactChecks(on);
            isRecording = on;
        };
        if (recordsContactChecks) context.sandbox.SetRecordContactChecks(false);
        const std::uint64_t firstStateMs = conditionTimeline ? branchTimeMs : preEvaluationTimeMs;
        const std::optional<PhysicsSandboxStateView> *state = nullptr;
        if (sharesUnchangedRun && firstStateMs < attemptStartMs) {
            state = &unchangedRun->At(firstStateMs);
        } else {
            ownStates[0].emplace(conditionTimeline
                    ? Require(context.sandbox.ReadState(), "reading the branch")
                    : AdvanceTo(
                            context.sandbox,
                            attemptStartMs,
                            preEvaluationTimeMs,
                            context.tickDurationMs,
                            context.control));
            state = &ownStates[0];
        }
        const std::optional<PhysicsSandboxStateView> *previous = state;
        // What the session gives of a tick may depend on the ones that passed:
        // it is given the last few again, and more until it is sure.
        const bool missesTicks = mayPassTogether && session->MissesTicks();
        LatelyKept lately;
        // The sandbox at the state reached again, and that state whole.
        const auto returnTo = [&](std::uint64_t timeMs, std::size_t view) {
            const LatelyKept::Kept *const from = lately.Before(timeMs);
            std::uint64_t fromMs = branchTimeMs;
            if (from != nullptr) {
                Require(context.sandbox.RestoreState(*from->state), "restoring attempt state");
                fromMs = from->timeMs;
            } else {
                auto inputs = Require(context.sandbox.ReadInputs(), "reading iteration inputs");
                Require(context.sandbox.RestoreState(branch), "restoring branch state");
                Require(context.sandbox.ReplaceInputs(std::move(inputs)), "replacing iteration inputs");
            }
            ownStates[view] = AdvanceTo(context.sandbox, fromMs, timeMs, context.tickDurationMs, context.control);
            drivenTick = drivenTickCount = 0u;
        };
        // (the state reached is one of drivenTicks)
        bool isPassed = false;
        const auto advance = [&](const char *operation, bool passes = false) {
            if (mayPassTogether && isPassed && !passes) {
                if (drivenTick != drivenTickCount) {
                    returnTo((*state)->timeMs, ownState);
                    record(true);
                } else ownStates[ownState] = Require(context.sandbox.ReadState(), "reading the state reached");
                isPassed = false;
            }
            previous = state;
            const std::uint64_t nextMs = (*state)->timeMs + context.tickDurationMs;
            if (isShared(nextMs)) {
                state = &unchangedRun->At(nextMs);
                return;
            }
            ownState ^= 1u;
            if (!ownStates[ownState]) ownStates[ownState].emplace();
            if (mayPassTogether && passes) {
                if (drivenTick == drivenTickCount) {
                    const std::uint64_t timeMs = nextMs - context.tickDurationMs;
                    const std::uint64_t left = timeMs < drivesUntilMs
                            ? (drivesUntilMs - timeMs) / context.tickDurationMs : 1u;
                    drivenTick = 0u;
                    drivenTickCount = static_cast<std::size_t>(std::min<std::uint64_t>(
                            {left, kTicksAtOnce, session->TicksWithoutImprovement(**previous, *best.evaluation)}));
                    if (missesTicks && lately.Wants(timeMs, context.tickDurationMs))
                        lately.Keep(Require(context.sandbox.CaptureState(), "capturing attempt state"), timeMs);
                    // (one alone is as fast as it is)
                    if (drivenTickCount < 2u) drivenTickCount = 0u;
                    else Require(context.sandbox.AdvanceTicks(static_cast<std::uint32_t>(drivenTickCount), drivenTicks),
                                 operation);
                }
                if (drivenTick != drivenTickCount) {
                    drivenTicks.Read(drivenTick++, *ownStates[ownState]);
                    isPassed = true;
                    state = &ownStates[ownState];
                    return;
                }
                isPassed = false;
            }
            if (onlyDrives) {
                if (drivenTick == drivenTickCount) {
                    const std::uint64_t timeMs = nextMs - context.tickDurationMs;
                    const std::uint64_t left = timeMs < drivesUntilMs
                            ? (drivesUntilMs - timeMs) / context.tickDurationMs : 1u;
                    drivenTickCount = static_cast<std::size_t>(std::clamp<std::uint64_t>(left, 1u, ticksAtOnce));
                    ticksAtOnce = std::min<std::size_t>(ticksAtOnce * 2u, kTicksAtOnce);
                    Require(context.sandbox.AdvanceTicks(static_cast<std::uint32_t>(drivenTickCount), drivenTicks),
                            operation);
                    drivenTick = 0u;
                }
                drivenTicks.Read(drivenTick++, *ownStates[ownState]);
            } else {
                Require(context.sandbox.AdvanceTicks(1u, *ownStates[ownState]), operation);
            }
            state = &ownStates[ownState];
        };
        // As AdvanceWatching.
        while (conditionTimeline && (*state)->timeMs < preEvaluationTimeMs) {
            CheckCancellation(context.control);
            advance("advancing sandbox");
            if ((*state)->raceGivenUp) break;  // this tick and all later ones count for nothing
            context.condition->Tick(**previous, **state,
                                    attemptClock ? attemptClock((*state)->timeMs) : ConditionExecutionContext{},
                                    windows);
            if (attemptClock && (windows.failed || (*state)->raceCompleted)) break;
        }
        // The sandbox is not at the state reached, or there is only some of it.
        const auto isBehindSandbox = [&] {
            return onlyDrives || (sharesUnchangedRun && (*state)->timeMs < attemptStartMs);
        };
        const auto runWhole = [&] {
            evaluatorCalls = evaluatorCallsBefore;
            needsWholeRun = true;
            return false;
        };
        std::optional<EvaluationSample> cumulativeSample;
        PhysicsSandboxStateView cumulativeView{};
        bool accumulated = false;
        bool passed = false;
        ConditionExecutionContext conditionContext;
        if (!readsClock) {
            conditionContext = conditionContextAt(0u, 0.0);
            session->SetExecutionContext(conditionContext);
        }
        // Improvements are all that is wanted of an attempt: its other ticks
        // can go without contact checks.
        const bool mayPassTicks = recordsContactChecks && !needsNoContactChecks && source == SearchWinnerSource::Mutation &&
                best.evaluation && !windowed && !referenceState && !compareAtEnd &&
                (!session->MissesTicks() || (mayPassTogether && missedTicks.ArePassed()));
        // Without conditions all that a worse tick leaves is its count.
        const bool skipsWorseTicks = onlyDrives && !needsNoContactChecks && context.condition == nullptr &&
                !referenceState && !compareAtEnd;
        bool hasMissed = false;
        std::uint64_t firstMissed = 0u;
        // (none missed since, but the session's memory is still unknown)
        bool owesMemory = false;
        std::vector<bool> wereEligible;
        const auto observeAgain = [&](std::uint64_t tick) {
            const std::uint64_t reachedMs = (*state)->timeMs;
            const auto beforeMs = [&](std::uint64_t which) {
                return reachedMs - (tick - which + 1u) * context.tickDurationMs;
            };
            std::optional<EvaluationSample> sample;
            if (!owesMemory) session->KeepMemory();
            for (std::uint64_t count = 4u;; count *= 8u) {
                const std::uint64_t first = tick > firstMissed + count ? tick - count : firstMissed;
                if (first == firstMissed) session->RecallMemory();
                else session->ForgetMemory();
                const bool wasShared = isShared(reachedMs);
                if (!wasShared) {
                    returnTo(beforeMs(first), ownState);
                    record(true);
                }
                for (std::uint64_t which = first; which <= tick; ++which) {
                    if (wasShared) {
                        previous = &unchangedRun->At(beforeMs(which));
                        state = &unchangedRun->At(beforeMs(which + 1u));
                    } else {
                        previous = &ownStates[ownState];
                        ownState ^= 1u;
                        if (!ownStates[ownState]) ownStates[ownState].emplace();
                        Require(context.sandbox.AdvanceTicks(1u, *ownStates[ownState]), "advancing evaluation tick");
                        state = &ownStates[ownState];
                    }
                    if (wereEligible[static_cast<std::size_t>(which)])
                        sample = session->ObserveForImprovement(*previous, **state, *incumbent());
                }
                missedTicks.repeated += tick - first + 1u;
                if (first == firstMissed || !session->IsUnsure()) break;
            }
            hasMissed = isPassed = false;
            owesMemory = session->IsMemoryUnknown();
            return sample;
        };
        for (std::uint64_t tick = 0u;
             tick < evaluationTicks && !session->IsComplete() && !windows.failed && !(*state)->raceGivenUp &&
             (!attemptLocalWindows || !(*state)->raceCompleted); ++tick) {
            // Targets whose samples only get worse with time cannot improve
            // past the incumbent's sample tick, so the attempt ends there
            // with exactly the result a full evaluation would give.
            if (source == SearchWinnerSource::Mutation && best.evaluation && !windowed && !referenceState) {
                if (const std::optional<double> latest =
                            context.evaluator.LatestImprovingTimeMs(
                                    *best.evaluation)) {
                    const double ticks =
                            std::ceil(*latest / context.tickDurationMs);
                    if (static_cast<double>((*state)->timeMs) >=
                        ticks * context.tickDurationMs) {
                        break;
                    }
                }
            }
            // (asked for under a lock that all threads share)
            if (tick % 32u == 0u) CheckCancellation(context.control);
            // (the last tick of the batch has the checks after it)
            if (skipsWorseTicks && drivenTick + 1u < drivenTickCount) {
                const std::size_t worse = session->WorseTicks(
                        drivenTicks, drivenTick, drivenTickCount - 1u, *best.evaluation);
                if (worse != 0u) {
                    drivenTick += worse;
                    drivenTicks.Read(drivenTick - 1u, *ownStates[ownState]);
                    previous = state = &ownStates[ownState];
                    evaluatorCalls += worse;
                    if (tick % 32u + worse >= 32u) CheckCancellation(context.control);
                    tick += worse;
                }
            }
            const bool passes = mayPassTicks &&
                    (hasMissed || !session->MayImproveNext(**state, *best.evaluation));
            if (!passes && drivenTick == drivenTickCount) record(true);
            else record(false);
            advance("advancing evaluation tick", passes);
            passed = passes && ((*state)->raceGivenUp ||
                                !session->MissedImprovement(**previous, **state, *best.evaluation));
            if (passes && !passed && !hasMissed && !isShared((*state)->timeMs)) {
                // The tick again, with its contact checks.
                const std::size_t before = ownState ^ 1u;
                std::optional<PhysicsSandboxStateView> shared;
                const bool isOwn = previous == &ownStates[before];
                if (!isOwn) shared = ownStates[before];
                returnTo((*previous)->timeMs, before);
                if (!isOwn) ownStates[before] = std::move(shared);
                isPassed = false;
                record(true);
                Require(context.sandbox.AdvanceTicks(1u, *ownStates[ownState]), "advancing evaluation tick");
            }
            if ((*state)->raceGivenUp) break;
            if (readsClock) {
                conditionContext = conditionContextAt((*state)->timeMs,nowSeconds());
                session->SetExecutionContext(conditionContext);
            }
            const bool eligible = context.condition == nullptr ||
                    (conditionTimeline ? context.condition->Tick(**previous, **state, conditionContext, windows)
                                       : context.condition->Evaluate(**previous, **state, conditionContext));
            if (!eligible) session->ObserveRejectedTick(**previous, **state);
            if (eligible) ++evaluatorCalls;
            if (mayPassTicks && session->MissesTicks()) wereEligible.push_back(eligible);
            if (passed) {
                if (eligible && session->MissesTicks()) {
                    if (!hasMissed && !owesMemory) firstMissed = tick;
                    hasMissed = true;
                    ++missedTicks.passed;
                }
                if ((*state)->raceCompleted) break;
                continue;
            }
            if (compareAtEnd) {
                const std::optional<double> sampleMs = eligible
                        ? session->Accumulate(*previous, **state)
                        : std::nullopt;
                if (sampleMs) {
                    // the state where the best was reached
                    if (!onlyDrives && (!accumulated || *sampleMs == static_cast<double>((*state)->timeMs))) {
                        cumulativeView = **state;
                    }
                    accumulated = true;
                }
                if ((*state)->raceCompleted) break;
                continue;
            }
            const bool owedMemory = owesMemory && !hasMissed && eligible;
            std::optional<EvaluationSample> sample = !eligible
                    ? std::nullopt
                    : hasMissed
                    ? observeAgain(tick)
                    : !referenceState && incumbent()
                    ? session->ObserveForImprovement(*previous, **state, *incumbent())
                    : session->Observe(*previous, **state);
            if (owedMemory) {
                if (session->IsUnsure()) sample = observeAgain(tick);
                else owesMemory = session->IsMemoryUnknown();
            }
            if (!sample) {
                if ((*state)->raceCompleted) break;
                continue;
            }
            if (!std::isfinite(sample->score) ||
                !std::isfinite(sample->timeMs)) {
                throw std::runtime_error(
                        "iteration evaluator returned a non-finite result");
            }
            if (referenceState) {
                // In this mode a candidate cannot change its own reference
                // while it is still running. Rank its samples independently
                // and compare only after all temporal conditions qualify it.
                if (!cumulativeSample || ImprovesSearchResult(
                            context.evaluator, *sample, inputCount, *cumulativeSample, inputCount)) {
                    cumulativeSample = sample;
                    if (!onlyDrives) cumulativeView = **state;
                }
                if ((*state)->raceCompleted) break;
                continue;
            }
            if (incumbent() &&
                !ImprovesSearchResult(
                        context.evaluator,
                        *sample,
                        inputCount,
                        *incumbent(),
                        incumbentInputCount())) {
                if ((*state)->raceCompleted) break;
                continue;
            }

            if (isBehindSandbox()) {
                if (!windowed) return runWhole();
                pendingSample = sample;
                if ((*state)->raceCompleted) break;
                continue;
            }
            pendingSample.reset();
            BestIteration &into = windowed ? (pending ? *pending : pending.emplace()) : best;
            into.evaluation = sample;
            into.source = source;
            into.iterationIndex = iterationIndex;
            into.mutationCount = mutationCount;
            into.view = **state;
            into.snapshot = Require(context.sandbox.CaptureState(),
                                    "capturing improved state");
            into.inputs = Require(context.sandbox.ReadInputs(),
                                  "reading improved inputs");
            if (windowed) {
                if ((*state)->raceCompleted) break;
                continue;
            }
            improved = true;
            if (source == SearchWinnerSource::Mutation) {
                ++mutationImprovementCount;
                lastImprovementElapsed =
                        std::chrono::steady_clock::now() - started;
                lastImprovementTimeSeconds = readsClock ? conditionContext.currentTimeSeconds : nowSeconds();
                reportLive(true);
            } else {
                reportLive(false);
            }
            if ((*state)->raceCompleted) break;
        }
        record(true);
        if (needsNoContactChecks) context.sandbox.SetRecordContactChecks(true);
        if (accumulated) {
            cumulativeSample = session->Accumulated();
            if (!std::isfinite(cumulativeSample->score) || !std::isfinite(cumulativeSample->timeMs)) {
                throw std::runtime_error("iteration evaluator returned a non-finite result");
            }
        }
        if (windowed) {
            // the rest of the windows, past the target's
            const std::uint64_t windowsEnd = std::min<std::uint64_t>(
                    static_cast<std::uint64_t>(context.condition->WindowsEndMs()), context.simulationHorizonMs);
            while (!windows.failed && !(*state)->raceCompleted && !(*state)->raceGivenUp &&
                   (*state)->timeMs < windowsEnd) {
                CheckCancellation(context.control);
                advance("advancing evaluation tick");
                if ((*state)->raceGivenUp) break;
                const ConditionExecutionContext tailContext = referenceState || attemptLocalWindows
                        ? conditionContextAt((*state)->timeMs,nowSeconds())
                        : ConditionExecutionContext{};
                context.condition->Tick(**previous, **state, tailContext, windows);
            }
            if (!context.condition->Met(windows)) {
                pending.reset();
                pendingSample.reset();
                cumulativeSample.reset();
            }
            if (pendingSample) return runWhole();
            if (pending) {
                best = std::move(*pending);
                best.clock = evidence;
                improved = true;
                if (source == SearchWinnerSource::Mutation) {
                    ++mutationImprovementCount;
                    lastImprovementElapsed = std::chrono::steady_clock::now() - started;
                    lastImprovementTimeSeconds = std::chrono::duration<double>(
                            std::chrono::system_clock::now().time_since_epoch()).count();
                    reportLive(true);
                } else {
                    reportLive(false);
                }
            }
        }
        if (cumulativeSample && (!lease || (context.control && context.control->verifyOrderedAttempt)) &&
            (!best.evaluation || ImprovesSearchResult(
                    context.evaluator, *cumulativeSample, inputCount,
                    *best.evaluation, best.inputs.size()))) {
            if (isBehindSandbox()) return runWhole();
            auto inputs = Require(context.sandbox.ReadInputs(),
                                  "reading improved inputs");
            auto snapshot = Require(context.sandbox.CaptureState(),
                                    "capturing improved state");
            if (cumulativeView.timeMs != (*state)->timeMs) {
                // Scripted targets retain the tick at which the first
                // objective was best. Qualification may not finish until much
                // later. Rebuild only a qualified winner, using its full,
                // final input timeline, and leave the attempt at its end.
                const auto initial = Require(context.sandbox.RestoreState(branch),
                                             "restoring qualified attempt's branch");
                Require(context.sandbox.ReplaceInputs(inputs),
                        "applying qualified attempt's inputs");
                const auto scored = AdvanceTo(context.sandbox, initial.timeMs,
                                              cumulativeView.timeMs, context.tickDurationMs,
                                              context.control);
                if (!SameState(scored, cumulativeView)) {
                    throw std::runtime_error(
                            "qualified attempt does not reproduce its scoring tick");
                }
                auto scoringSnapshot = Require(context.sandbox.CaptureState(),
                                               "capturing qualified scoring tick");
                Require(context.sandbox.RestoreState(snapshot),
                        "restoring qualified attempt's end");
                snapshot = std::move(scoringSnapshot);
            }
            best.clock = evidence;
            best.evaluation = *cumulativeSample;
            best.source = source;
            best.iterationIndex = iterationIndex;
            best.mutationCount = mutationCount;
            best.view = cumulativeView;
            best.snapshot = std::move(snapshot);
            best.inputs = std::move(inputs);
            improved = true;
            if (source == SearchWinnerSource::Mutation) {
                ++mutationImprovementCount;
                lastImprovementElapsed =
                        std::chrono::steady_clock::now() - started;
                lastImprovementTimeSeconds =
                        std::chrono::duration<double>(
                                std::chrono::system_clock::now()
                                        .time_since_epoch()).count();
                reportLive(true);
            } else {
                reportLive(false);
            }
        }
        if (context.control != nullptr &&
            context.control->attemptCompleted) {
            std::optional<SearchLiveUpdate> attempt;
            if (cumulativeSample && source == SearchWinnerSource::Mutation && context.control->mayBecomeBest &&
                !context.control->mayBecomeBest(*cumulativeSample, inputCount))
                cumulativeSample.reset();
            if (cumulativeSample && onlyDrives) return runWhole();
            if (cumulativeSample) {
                attempt.emplace();
                attempt->windowClock = evidence;
                attempt->winnerSource = source;
                attempt->winningIterationIndex = iterationIndex;
                attempt->winningMutationCount = mutationCount;
                attempt->bestScore = cumulativeSample->score;
                attempt->bestEvaluationTimeMs =
                        cumulativeSample->timeMs;
                attempt->bestEvaluationDescription =
                        cumulativeSample->description;
                attempt->bestState = cumulativeView;
                attempt->bestInputs = Require(
                        context.sandbox.ReadInputs(),
                        "reading completed attempt inputs");
                attempt->objectiveScores =
                        cumulativeSample->objectiveScores;
                attempt->metricValues =
                        cumulativeSample->metricValues;
                if (referenceState)
                    attempt->orderedReadings = std::make_shared<const std::vector<NativeConditionReading>>(
                            context.condition->ReadLastImprovementState(cumulativeView));
            }
            if (keepsCompleted) lastCompleted = attempt;
            context.control->attemptCompleted(
                    iterationIndex, std::move(attempt));
        }
        return improved;
    };

    ReportProgress(context.control, SearchProgressStage::Baseline, 0u);
    evaluateTimeline(
            lease ? SearchWinnerSource::Mutation : SearchWinnerSource::Baseline,
            lease ? std::optional<std::uint64_t>(lease->id) : std::nullopt,
            0u,
            baselineInputs.size());
    if (referenceState && !best.evaluation) {
        if (context.control && context.control->iterationLimit == 0u) throw NoEligibleEvaluation();
        throw std::invalid_argument("The base run has no score to seed the last improvement's car. "
                                    "Check the target and the other Conditions lines.");
    }
    reportLive(true);
    ReportProgress(context.control, SearchProgressStage::Mutations, 0u);

    if (context.control != nullptr &&
        context.control->iterationIndexStride == 0u) {
        throw std::invalid_argument(
                "iteration index stride must be greater than zero");
    }
    std::uint64_t iterationIndex = context.control == nullptr
            ? 0u
            : context.control->iterationIndexOffset;
    const std::uint64_t iterationIndexStride = context.control == nullptr
            ? 1u
            : context.control->iterationIndexStride;
    std::vector<PhysicsSandboxInputEvent> mutationBaselineInputs =
            baselineInputs;
    std::uint64_t mutationBaselineGeneration = 0u;
    const bool mayReuseTrace = current.playMode == forevervalidator::PlayMode::Race &&
            !current.stuntsScore && context.condition == nullptr &&
            CanReuseVelocityScore(context.evaluator) &&
            (context.control == nullptr || !context.control->attemptCompleted);
    // An attempt's result depends on its inputs and the best to beat alone:
    // one that repeats an earlier one is known.
    const bool mayRepeat = !leasing &&
            !(context.condition != nullptr &&
              (context.condition->UsesSearchClock() || context.condition->UsesAttemptNumber())) &&
            !context.evaluator.UsesSearchClock() && !context.evaluator.UsesAttemptNumber() &&
            (context.control == nullptr ||
             (!context.control->recordWindowClock && !context.control->verifyWindowClock &&
              !context.control->verifyOrderedAttempt));
    KnownAttempts knownAttempts;
    std::optional<DrivingInputTrace> mutationBaselineTrace;
    if (mayReuseTrace) mutationBaselineTrace.emplace(mutationBaselineInputs, context.tickDurationMs);
    const auto originalEvaluation = best.evaluation;
    auto mutationBaselineEvaluation = originalEvaluation;
    // Tree and Adaptive with the last improvement's car: each attempt
    // changes a few segments of the inputs (segment_attempts.h).
    const std::uint64_t firstIteration = iterationIndex;
    std::optional<SegmentSchedule> segmentSchedule;
    std::optional<SegmentAttempts> segmentAttempts;
    std::vector<MutationTimeRange> segments;
    if (treeSettings_ && referenceState &&
        (context.control == nullptr || context.control->iterationLimit != 0u)) {
        const MutationTimeRange window = context.mutator.AffectedTimeRange();
        segments = TreeSegmentRanges(window.minimumTimeMs, std::min(window.maximumTimeMs, evaluationPlan.endTimeMs),
                                     treeSettings_->segmentCount, context.tickDurationMs);
        segmentAttempts.emplace(context.mutator, segments, context.tickDurationMs, branchStartMs);
        segmentSchedule.emplace(static_cast<std::uint32_t>(segments.size()), *treeSettings_);
    }
    const auto sameInputs = [](const auto &left, const auto &right) {
        return std::equal(left.begin(), left.end(), right.begin(), right.end(), SameInputEvent);
    };
    std::optional<bool> sharedOutsidePatch;
    if (context.control == nullptr || context.control->iterationLimit != 0u) {
        const std::uint64_t lastChangeMs = static_cast<std::uint64_t>(std::max<std::int64_t>(
                0, std::min<std::int64_t>(context.mutator.AffectedTimeRange().maximumTimeMs,
                                          conditionTimeline ? static_cast<std::int64_t>(context.simulationHorizonMs)
                                                            : evaluationPlan.endTimeMs)));
        unchangedRun.emplace(branch, branchTimeMs, conditionTimeline ? branchTimeMs : preEvaluationTimeMs,
                             lastChangeMs, context.tickDurationMs, recordsContactChecks);
        unchangedRun->SetInputs(mutationBaselineInputs);
    }
    // Brings the sandbox to an attempt's start with its inputs replaced. A
    // patch replaces the branch's own inputs: where the unchanged ones differ
    // from those outside of it too, the attempt runs from the branch.
    const auto beginAttempt = [&](MutationResult &mutation) {
        const auto before = [](const PhysicsSandboxInputEvent &event, std::int64_t timeMs) {
            return event.timeMs < timeMs;
        };
        const auto after = [](std::int64_t timeMs, const PhysicsSandboxInputEvent &event) {
            return timeMs < event.timeMs;
        };
        sharesUnchangedRun = false;
        attemptStartMs = branchTimeMs;
        const std::int64_t horizonMs = context.simulationHorizonMs;
        if (!mutation.windowPatch) {
            std::vector<PhysicsSandboxInputEvent> &inputs = mutation.inputs;
            if (!unchangedRun) {
                Require(context.sandbox.RestoreState(branch), "restoring branch state");
                Require(context.sandbox.ReplaceInputs(std::move(inputs)), "replacing iteration inputs");
                return;
            }
            const auto [first, unchangedFirst] = std::mismatch(
                    inputs.begin(), inputs.end(), mutationBaselineInputs.begin(), mutationBaselineInputs.end(),
                    SameInputEvent);
            std::int64_t changedMs = std::numeric_limits<std::int64_t>::max();
            if (first != inputs.end()) changedMs = first->timeMs;
            if (unchangedFirst != mutationBaselineInputs.end())
                changedMs = std::min<std::int64_t>(changedMs, unchangedFirst->timeMs);
            attemptStartMs = unchangedRun->Start(context.sandbox, changedMs, context.control);
            sharesUnchangedRun = attemptStartMs != branchTimeMs;
            // The last event that differs, and a window up to it.
            const auto [last, unchangedLast] = std::mismatch(
                    inputs.rbegin(), std::make_reverse_iterator(first), mutationBaselineInputs.rbegin(),
                    std::make_reverse_iterator(unchangedFirst), SameInputEvent);
            const std::int64_t startMs = static_cast<std::int64_t>(attemptStartMs);
            std::int64_t lastMs = startMs;
            if (last != inputs.rend()) lastMs = std::max<std::int64_t>(lastMs, last->timeMs);
            if (unchangedLast != mutationBaselineInputs.rend())
                lastMs = std::max<std::int64_t>(lastMs, unchangedLast->timeMs);
            lastMs += (context.tickDurationMs - lastMs % context.tickDurationMs) % context.tickDurationMs;
            if (!unchangedRun->HoldsInputs() || lastMs > horizonMs) {
                Require(context.sandbox.ReplaceInputs(std::move(inputs)), "replacing iteration inputs");
                return;
            }
            Require(context.sandbox.ReplaceInputWindow(
                            startMs, lastMs,
                            {std::lower_bound(inputs.begin(), inputs.end(), startMs, before),
                             std::upper_bound(inputs.begin(), inputs.end(), lastMs, after)}),
                    "replacing iteration input window");
            return;
        }
        MutationWindowPatch &patch = *mutation.windowPatch;
        patch.minimumTimeMs = std::min(patch.minimumTimeMs, horizonMs);
        patch.maximumTimeMs = std::min(patch.maximumTimeMs, horizonMs);
        for (PhysicsSandboxInputEvent &event : patch.events) {
            event.timeMs = std::min<std::int64_t>(event.timeMs, horizonMs);
        }
        if (unchangedRun && !sharedOutsidePatch) {
            sharedOutsidePatch = mutationBaselineInputs.size() == baselineInputs.size() &&
                    sameInputs(mutationBaselineInputs, baselineInputs);
            if (!*sharedOutsidePatch) {
                const auto outside = [&](const std::vector<PhysicsSandboxInputEvent> &inputs) {
                    auto first = std::lower_bound(inputs.begin(), inputs.end(), patch.minimumTimeMs, before);
                    std::vector<PhysicsSandboxInputEvent> rest(inputs.begin(), first);
                    rest.insert(rest.end(), std::upper_bound(first, inputs.end(), patch.maximumTimeMs, after),
                                inputs.end());
                    return std::make_pair(static_cast<std::size_t>(first - inputs.begin()), std::move(rest));
                };
                const auto unchanged = outside(mutationBaselineInputs), own = outside(baselineInputs);
                sharedOutsidePatch = unchanged.first == own.first && sameInputs(unchanged.second, own.second);
            }
        }
        if (unchangedRun && *sharedOutsidePatch) {
            const auto first = std::lower_bound(mutationBaselineInputs.begin(), mutationBaselineInputs.end(),
                                                patch.minimumTimeMs, before);
            const auto last = std::upper_bound(first, mutationBaselineInputs.end(), patch.maximumTimeMs, after);
            const auto differs = std::mismatch(patch.events.begin(), patch.events.end(), first, last, SameInputEvent);
            std::int64_t changedMs = std::numeric_limits<std::int64_t>::max();
            if (differs.first != patch.events.end()) changedMs = differs.first->timeMs;
            if (differs.second != last) changedMs = std::min<std::int64_t>(changedMs, differs.second->timeMs);
            attemptStartMs = unchangedRun->Start(context.sandbox, changedMs, context.control);
            sharesUnchangedRun = attemptStartMs != branchTimeMs;
            if (static_cast<std::int64_t>(attemptStartMs) > patch.minimumTimeMs) {
                // The inputs before the start are the same and past.
                patch.minimumTimeMs = std::min(static_cast<std::int64_t>(attemptStartMs), patch.maximumTimeMs);
                patch.events.erase(patch.events.begin(),
                                   std::lower_bound(patch.events.begin(), patch.events.end(),
                                                    patch.minimumTimeMs, before));
            }
        } else {
            Require(context.sandbox.RestoreState(branch), "restoring branch state");
        }
        Require(context.sandbox.ReplaceInputWindow(patch.minimumTimeMs, patch.maximumTimeMs, std::move(patch.events)),
                "replacing iteration input window");
    };
    const auto mutationBaselineChanged = [&] {
        sharedOutsidePatch.reset();
        knownAttempts.Forget();
        if (mutationBaselineTrace) mutationBaselineTrace.emplace(mutationBaselineInputs, context.tickDurationMs);
        if (unchangedRun) unchangedRun->SetInputs(mutationBaselineInputs);
        if (referenceState) pruneRedundantAnalogInsertions = mayPrune(mutationBaselineInputs);
    };
    // Several devices on one search (this thread one of a CPU device's): the
    // candidates come from the search's one sequence, a block at a time.
    const bool claiming = context.control != nullptr &&
            static_cast<bool>(context.control->claimIterations);
    std::uint64_t claimedNext = 0u, claimedEnd = 0u;
    std::optional<std::uint64_t> sharedRevision;
    // What the attempts change from here on: another thread's best, or this
    // one's (nullopt).
    const auto takeBase = [&](std::optional<std::vector<PhysicsSandboxInputEvent>> sharedBaseline) {
        if (mayReuseTrace) {
            if (!sharedBaseline || sameInputs(*sharedBaseline, best.inputs))
                mutationBaselineEvaluation = best.evaluation;
            else if (sameInputs(*sharedBaseline, baselineInputs))
                mutationBaselineEvaluation = originalEvaluation;
            else
                mutationBaselineEvaluation.reset();
        }
        if (sameInputs(sharedBaseline ? *sharedBaseline : best.inputs, mutationBaselineInputs)) return;
        mutationBaselineInputs = sharedBaseline ? std::move(*sharedBaseline) : best.inputs;
        ++mutationBaselineGeneration;
        mutationBaselineChanged();
    };
    // While improvements are collected: the attempt's base. False: the
    // search stopped while this thread waited for the others.
    std::optional<std::uint64_t> collection;
    const auto enterCollection = [&](std::uint64_t attempt) {
        const std::uint64_t now = collections.Of(attempt);
        if (leasing || !collections.On() || collection == now) return true;
        collection = now;
        std::optional<std::vector<PhysicsSandboxInputEvent>> base;
        if (context.control != nullptr && context.control->collectedBase) {
            base = context.control->collectedBase(now, CollectedBest(best));
            if (StopRequested(context.control)) return false;
        } else {
            if (context.control != nullptr && context.control->promotedBaselineInputs)
                base = context.control->promotedBaselineInputs();
            if (!base && best.source == SearchWinnerSource::Mutation) base = best.inputs;
        }
        if (base && !sameInputs(*base, mutationBaselineInputs)) takeBase(std::move(base));
        return true;
    };
    while (!StopRequested(context.control) &&
           !IterationLimitReached(context.control, iterations)) {
        // (before this thread takes its turn: it may wait for the others)
        if (!claiming && !enterCollection(iterationIndex)) break;
        if (!WaitForCpuTurn(context.control)) break;
        if (leasing) {
            lease = context.control->leaseOrderedCpuAttempt();
            if (!lease) break;
            iterationIndex = lease->id;
            if (autoPromoteBest && mutationBaselineGeneration != lease->BaseEpoch()) {
                mutationBaselineInputs = lease->BaseInputs();
                mutationBaselineGeneration = lease->BaseEpoch();
                mutationBaselineChanged();
            }
        }
        BeginIteration(context.control);
        if (claiming) {
            if (claimedNext == claimedEnd) {
                // (one that is waited for: the pool ranks attempts in ID order)
                const std::uint32_t block = context.control->attemptCompleted ? 1u : 256u;
                claimedNext = context.control->claimIterations(block);
                claimedEnd = claimedNext + block;
            }
            iterationIndex = claimedNext++;
            if (!enterCollection(iterationIndex)) break;
        }
        MutationResult mutation;
        if (segmentAttempts) {
            const std::optional<std::uint64_t> improvedAt = lease ? lease->accepted->winningIterationIndex
                    : best.source == SearchWinnerSource::Mutation ? best.iterationIndex : std::nullopt;
            mutation = segmentAttempts->Draw(
                    mutationBaselineInputs, iterationIndex,
                    segmentSchedule->ChangedSegments(
                            AttemptsSinceImprovement(iterationIndex, improvedAt, firstIteration)),
                    pruneRedundantAnalogInsertions);
        } else {
            MutationRequest draw{mutationBaselineInputs,
                                 iterationIndex,
                                 0u,
                                 context.tickDurationMs,
                                 referenceState ? branchStartMs : earliestMutationTimeMs,
                                 !referenceState,
                                 mutationBaselineGeneration,
                                 pruneRedundantAnalogInsertions};
            // (as the other engines draw it)
            draw.keepInputTimes = referenceState;
            mutation = context.mutator.Mutate(draw);
        }
        CheckCancellation(context.control);
        ++iterations;
        bool improved = false;
        if (mutation.mutationCount != 0u) {
            totalMutationCount += mutation.mutationCount;
            const std::size_t inputCount = mutation.windowPatch
                    ? InputCountAfterWindowPatch(
                              mutationBaselineInputs,
                              *mutation.windowPatch)
                    : mutation.inputs.size();
            // The score is already known when this draw has the same
            // held controls as the evaluated base. Keep the draw count,
            // its ID and mutation metrics. A shorter equal-score script
            // might win on the input count tie-break; run those unchanged.
            // Equal draws still count, even if an unbounded search keeps
            // seeing only these until the user stops it.
            const bool knownCannotWin = mutationBaselineTrace && mutationBaselineEvaluation &&
                    best.evaluation && !ImprovesSearchResult(
                            context.evaluator, *mutationBaselineEvaluation, inputCount,
                            *best.evaluation, best.inputs.size()) &&
                    (mutation.windowPatch
                            ? (mutation.windowPatch->maximumTimeMs <= context.simulationHorizonMs &&
                               mutationBaselineTrace->Same(*mutation.windowPatch))
                            : mutationBaselineTrace->Same(mutation.inputs));
            const KnownAttempt *known = nullptr;
            if (!knownCannotWin && mayRepeat) {
                known = knownAttempts.Find(mutation);
                if (known != nullptr && inputCount < known->inputCount) known = nullptr;
            }
            if (known != nullptr) {
                evaluatorCalls += known->evaluatorCalls;
                if (context.control != nullptr && context.control->attemptCompleted) {
                    std::optional<SearchLiveUpdate> completed = known->completed;
                    if (completed) {
                        completed->winningIterationIndex = iterationIndex;
                        completed->winningMutationCount = mutation.mutationCount;
                        beginAttempt(mutation);
                        completed->bestInputs = Require(
                                context.sandbox.ReadInputs(), "reading completed attempt inputs");
                    }
                    context.control->attemptCompleted(iterationIndex, std::move(completed));
                }
            } else if (!knownCannotWin) {
                beginAttempt(mutation);
                keepsCompleted = mayRepeat;
                const std::uint64_t evaluatorCallsBefore = evaluatorCalls;
                const auto evaluate = [&] {
                    improved = evaluateTimeline(
                            SearchWinnerSource::Mutation,
                            iterationIndex,
                            mutation.mutationCount,
                            inputCount);
                };
                evaluate();
                if (needsWholeRun) {
                    std::vector<PhysicsSandboxInputEvent> inputs = Require(
                            context.sandbox.ReadInputs(), "reading iteration inputs");
                    sharesUnchangedRun = false;
                    attemptStartMs = branchTimeMs;
                    Require(context.sandbox.RestoreState(branch), "restoring branch state");
                    Require(context.sandbox.ReplaceInputs(std::move(inputs)), "replacing iteration inputs");
                    evaluate();
                    needsWholeRun = false;
                }
                if (improved) {
                    knownAttempts.Forget();
                } else if (mayRepeat) {
                    knownAttempts.Keep({inputCount, evaluatorCalls - evaluatorCallsBefore, std::move(lastCompleted)});
                }
                if (improved && autoPromoteBest) {
                    best.mutationCount = EffectiveInputChangeCount(
                            baselineInputs, best.inputs);
                }
            }
        }
        // An attempt that changed nothing ran nothing, but its ID is waited for.
        if (mutation.mutationCount == 0u && context.control != nullptr && context.control->attemptCompleted) {
            context.control->attemptCompleted(iterationIndex, std::nullopt);
        }
        // (the shared best is asked for when there may be another)
        std::optional<std::uint64_t> revision;
        if (context.control != nullptr && context.control->promotedBaselineRevision)
            revision = context.control->promotedBaselineRevision();
        if (autoPromoteBest && !leasing && !collections.On() &&
            (improved || !revision || revision != sharedRevision)) {
            sharedRevision = revision;
            std::optional<std::vector<PhysicsSandboxInputEvent>>
                    sharedBaseline;
            if (context.control != nullptr &&
                context.control->promotedBaselineInputs) {
                sharedBaseline =
                        context.control->promotedBaselineInputs();
            }
            if (sharedBaseline || improved) takeBase(std::move(sharedBaseline));
        }
        reportLive(false);
        if (claiming || leasing) continue;
        if (iterationIndex >
            std::numeric_limits<std::uint64_t>::max() -
                    iterationIndexStride) {
            throw std::overflow_error("iteration sequence exhausted");
        }
        iterationIndex += iterationIndexStride;
    }

    CheckCancellation(context.control);
    if (context.control != nullptr && context.control->collectedBase)
        context.control->collectedBase(kNoCollection, CollectedBest(best));
    reportLive(true);
    if (!best.evaluation || !best.snapshot) {
        const AttemptWindowCounts counts{iterations, evaluatorCalls, totalMutationCount};
        throw NoEligibleEvaluation(counts);
    }
    const PhysicsSandboxStateView restored = Require(
            context.sandbox.RestoreState(*best.snapshot),
            "restoring global best state");
    if (!SameState(restored, best.view)) {
        throw std::runtime_error(
                "restored global best does not match its captured state");
    }
    const bool mutationWon = best.source == SearchWinnerSource::Mutation;
    if (mutationWon != (mutationImprovementCount > 0u)) {
        throw std::runtime_error(
                "mutation winner and improvement count are inconsistent");
    }

    return SearchResult{
            best.source,
            best.iterationIndex,
            best.mutationCount,
            best.evaluation->score,
            best.evaluation->timeMs,
            best.evaluation->description,
            best.view,
            std::move(best.inputs),
            {},
            iterations,
            evaluatorCalls,
            mutationImprovementCount,
            totalMutationCount,
            std::chrono::steady_clock::now() - started,
            lastImprovementElapsed,
            *best.snapshot,
            best.evaluation->objectiveScores,
            best.evaluation->metricValues,
            best.clock};
}

}  // namespace forevertas
