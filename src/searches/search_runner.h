#ifndef FOREVERTAS_SEARCHES_SEARCH_RUNNER_H
#define FOREVERTAS_SEARCHES_SEARCH_RUNNER_H

#include "input_timeline_time.h"
#include "conditions/condition_program.h"
#include "evaluators/iteration_evaluator.h"
#include "mutations/input_event_formatter.h"
#include "physics_backend.h"
#include "searches/algorithm_registry.h"
#include "searches/search_algorithm.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace forevertas {

inline constexpr std::uint32_t kSearchTickDurationMs =
        kInputTimelineTickDurationMs;
// Attempts at once on a card whose search does not calibrate them. (RTX 5060, a run of 6 s: a third of the exact engine's
// highest rate; 256, the default before, a thirtieth.)
inline constexpr std::uint32_t kDefaultCudaParallelSampleCount = 4096u;
inline constexpr std::uint32_t kMaximumCpuWorkerCount = 256u;
inline constexpr std::uint32_t kDefaultSimulationHorizonMs = 6000u;
inline constexpr std::uint32_t kMaximumSimulationHorizonMs = 2147481040u;
// A search thread's stack: searches run deep with large frames (a GPU
// session's set-up alone takes more than the 1 MB Windows gives a thread).
inline constexpr std::size_t kSearchThreadStackBytes = 64u * 1024u * 1024u;

inline std::uint32_t DefaultCpuWorkerCount() noexcept {
    const std::uint32_t detected = std::thread::hardware_concurrency();
    return detected == 0u
            ? 1u
            : std::min(detected, kMaximumCpuWorkerCount);
}

struct SearchRequest {
    SearchRequest(std::string packDirectoryValue,
                  std::string replayPathValue)
        : packDirectory(std::move(packDirectoryValue)),
          replayPath(std::move(replayPathValue)) {}

    std::string packDirectory;
    std::string replayPath;
    PhysicsBackend backend = PhysicsBackend::Reference;
    std::uint32_t parallelSampleCount = 1u;
    // Batch calibration, on CUDA and HIP alike.
    bool calibrateCudaParallelSampleCount = false;
    OptionConfiguration searchAlgorithm =
            DefaultSearchAlgorithmConfiguration();
    std::vector<OptionConfiguration> modifiers =
            DefaultModifierConfigurations();
    OptionConfiguration evaluationTarget =
            DefaultEvaluationTargetConfiguration();
    std::vector<ParsedInputCommand> baseInputCommands = {};
    std::uint32_t simulationHorizonMs = kDefaultSimulationHorizonMs;
    std::optional<ConditionProgram> condition;
    // The race's validation seed when the scenario does not carry the run's
    // (a map rebuilt from a run code); unset: the scenario's own.
    std::optional<std::uint32_t> validationSeed;
    // A device of a search on several devices that runs on another computer
    // (its remote worker's id); empty: this computer.
    std::string remoteDevice;
    // The map as the app that starts the search has it (its race rules'
    // fingerprint). Another computer that builds another one, because it
    // lacks a file or has one more, does not search. Unset: not compared.
    std::optional<std::uint64_t> mapFingerprint;
};

// That number for a search to send; unset when the map does not load.
std::optional<std::uint64_t> ReadMapFingerprint(const SearchRequest &request);

// The maps kept loaded between searches on that backend's device go (a
// search still running keeps its own until it ends).
void DropCachedGpuSandboxes(PhysicsBackend backend);

// A causal score-state reference needs one authoritative local publication
// order. Use this same rejections check in the UI and the search runner.
const char *LastImprovementSearchRestriction(const SearchRequest &request, bool deviceGroup = false);
// Stunts Conditions and Custom targets consume the native live score
// after each committed tick on CPU, CUDA and HIP searches.
bool AttemptWindowNeedsClock(const SearchRequest &request);
bool RequestUsesStuntPoints(const SearchRequest &request);
std::uint32_t RequestTemporalPredicateCount(const SearchRequest &request);
// Features that cannot be sent on the legacy room protocol.
bool RequestUsesBodyAngularVelocity(const SearchRequest &request);
// Whether the target's box is turned: a computer that does not know the angles
// would score a straight one. (The conditions' boxes are sent as compiled steps.)
bool RequestUsesTurnedBox(const SearchRequest &request);
// Whether the car's angles or car.cps are read: a computer from before 0.5.2
// reads other values.
bool RequestUsesPitchAndLapsOf052(const SearchRequest &request);
bool RequestUsesExtendedSearchFamily(const SearchRequest &request);
const char *HeldSearchFeature(const SearchRequest &request);
const char *StuntPointsSearchRestriction(const SearchRequest &request, bool deviceGroup = false);
const char *CarTriggerDistanceSearchRestriction(const SearchRequest &request, bool deviceGroup = false);

SearchResult RunSearch(
        const SearchRequest &request,
        const SearchRunControl *control = nullptr);

// One GPU of a search on several: its backend and batch settings.
struct SearchDevice {
    PhysicsBackend backend = PhysicsBackend::Cuda;
    std::uint32_t parallelSampleCount = 1u;
    bool calibrate = false;
    // A remote worker's id (docs/REMOTE.md): the device runs there.
    std::string remote;
};

// Runs a search request on one GPU (its backend's module).
using DeviceSearchRunner =
        std::function<SearchResult(const SearchRequest &, const SearchRunControl *)>;

// One search on several GPUs at once, sharing its best like CPU workers: each
// GPU runs the request through runOnDevice, with its own backend and batch
// settings and its own candidates.
SearchResult RunSearchOnDevices(
        const SearchRequest &request,
        const std::vector<SearchDevice> &devices,
        const DeviceSearchRunner &runOnDevice,
        const SearchRunControl *control = nullptr);

// Uses the search evaluator and condition, without mutation, promotion, or sampling.
// Auxiliary evaluation is always CPU Optimized with exact physics, independently of the search device.
// Whether a best beats another, as a search on `request` ranks them (from its
// target's settings alone: no map needed).
std::function<bool(const SearchLiveUpdate &, const SearchLiveUpdate &)> LiveImproves(const SearchRequest &request);

std::optional<SearchResult> EvaluateBaseline(
        const SearchRequest &request, const SearchRunControl *control = nullptr);

// What a search on `request` would try, shown while its settings change: the
// base run scored as the search scores it, and `count` attempts the passes
// make from it (iterations 0 to count - 1, as the search's first ones), each
// simulated from the earliest input a pass may change and scored. On this
// computer's CPU with exact physics; each run's car positions every tick.
struct PreviewedRun {
    std::vector<std::array<float, 3>> positions;
    std::optional<EvaluationSample> sample;
};
struct AttemptsPreview {
    PreviewedRun base;
    // best first; the ones without a score last
    std::vector<PreviewedRun> attempts;
};
AttemptsPreview PreviewAttempts(const SearchRequest &request, std::size_t count,
                                const SearchRunControl *control = nullptr);

// Where a search starts judging its target: the earliest input any pass may
// change (what came before is the base run's, the same in every iteration).
// Nullopt when a pass's settings are invalid.
std::optional<std::int64_t> EvaluationStartMs(
        const std::vector<OptionConfiguration> &modifiers,
        std::uint32_t simulationHorizonMs);

}  // namespace forevertas

#endif
