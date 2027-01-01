#include "searches/window_clock_evidence.h"
#include "searches/tree_search.h"

#include "searches/attempt_collections.h"
#include "searches/compute_turns.h"
#include "searches/finish_times_sought.h"
#include "searches/missed_ticks.h"

#include "mutations/input_event_utils.h"
#include "physics_backend.h"
#include "searches/basic_brute_force_search.h"
#include "searches/option_settings_utils.h"

#include <algorithm>
#include <type_traits>
#include <chrono>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace forevertas {
namespace {

using forevervalidator::DiscriminatedResult;
using forevervalidator::Vector3;
using forevervalidator::experimental::PhysicsSandbox;
using forevervalidator::experimental::PhysicsSandboxCarState;
using forevervalidator::experimental::PhysicsSandboxInputAction;
using forevervalidator::experimental::PhysicsSandboxInputEvent;
using forevervalidator::experimental::PhysicsSandboxState;
using forevervalidator::experimental::PhysicsSandboxStateView;

// The control and state helpers mirror BasicBruteForceSearch so both
// algorithms honour the same SearchRunControl contract.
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

bool SameInputs(const std::vector<PhysicsSandboxInputEvent> &left,
                const std::vector<PhysicsSandboxInputEvent> &right) {
    return left.size() == right.size() &&
            std::equal(left.begin(), left.end(), right.begin(),
                       [](const PhysicsSandboxInputEvent &first,
                          const PhysicsSandboxInputEvent &second) {
                           return SameInputEvent(first, second);
                       });
}

std::uint64_t HashInputs(const std::vector<PhysicsSandboxInputEvent> &events) {
    std::uint64_t hash = 1469598103934665603ull;
    const auto mix = [&hash](std::uint64_t value) {
        hash = (hash ^ value) * 1099511628211ull;
    };
    for (const PhysicsSandboxInputEvent &event : events) {
        mix(static_cast<std::uint64_t>(event.timeMs));
        mix(static_cast<std::uint64_t>(event.action));
        mix(static_cast<std::uint64_t>(event.value.kind));
        mix(static_cast<std::uint64_t>(
                static_cast<std::int64_t>(event.value.analog)));
        mix(static_cast<std::uint64_t>(event.value.switchState));
    }
    return hash;
}

// Earliest input time at which applying the patch changes the inputs, or
// nothing when the patch reproduces them.
std::optional<std::int64_t> FirstPatchedChangeMs(
        const std::vector<PhysicsSandboxInputEvent> &inputs,
        const MutationWindowPatch &patch) {
    auto current = std::lower_bound(
            inputs.begin(), inputs.end(), patch.minimumTimeMs,
            [](const PhysicsSandboxInputEvent &event, std::int64_t timeMs) {
                return event.timeMs < timeMs;
            });
    const auto last = std::upper_bound(
            current, inputs.end(), patch.maximumTimeMs,
            [](std::int64_t timeMs, const PhysicsSandboxInputEvent &event) {
                return timeMs < event.timeMs;
            });
    auto replacement = patch.events.begin();
    for (; current != last && replacement != patch.events.end();
         ++current, ++replacement) {
        if (!SameInputEvent(*current, *replacement)) {
            return std::min<std::int64_t>(current->timeMs,
                                          replacement->timeMs);
        }
    }
    if (current != last) return current->timeMs;
    if (replacement != patch.events.end()) return replacement->timeMs;
    return std::nullopt;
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
                    std::uint64_t completedWork) {
    if (control != nullptr && control->progressChanged) {
        control->progressChanged({stage, completedWork, 0u});
    }
}

PhysicsSandboxStateView AdvanceTo(PhysicsSandbox &sandbox,
                                  std::int64_t currentTimeMs,
                                  std::int64_t targetTimeMs,
                                  std::uint32_t tickDurationMs,
                                  const SearchRunControl *control) {
    if (currentTimeMs > targetTimeMs) {
        throw std::runtime_error("sandbox is already past the requested time");
    }
    if ((targetTimeMs - currentTimeMs) % tickDurationMs != 0) {
        throw std::runtime_error(
                "sandbox state time is not aligned to the tick duration");
    }
    if (currentTimeMs == targetTimeMs) {
        return Require(sandbox.ReadState(), "reading sandbox state");
    }
    constexpr std::uint32_t maxTicksPerAdvance = 128u;
    std::uint64_t ticksRemaining = static_cast<std::uint64_t>(
            (targetTimeMs - currentTimeMs) / tickDurationMs);
    PhysicsSandboxStateView state;
    while (ticksRemaining != 0u) {
        CheckCancellation(control);
        const std::uint32_t ticks = static_cast<std::uint32_t>(
                std::min<std::uint64_t>(ticksRemaining, maxTicksPerAdvance));
        state = Require(sandbox.AdvanceTicks(ticks), "advancing sandbox");
        ticksRemaining -= ticks;
    }
    CheckCancellation(control);
    return state;
}

double WallClockSeconds() {
    return std::chrono::duration<double>(
                   std::chrono::system_clock::now().time_since_epoch())
            .count();
}

std::optional<TreeSearchSettings> ParseTreeSettings(
        const OptionSettings &settings) {
    const auto segmentCount =
            ParseUnsignedDecimal32(settings.at("segmentCount"));
    const auto leafCount = ParseUnsignedDecimal32(settings.at("leafCount"));
    const auto branchedSegmentCount =
            ParseUnsignedDecimal32(settings.at("branchedSegmentCount"));
    const auto flatWorkerCount =
            ParseUnsignedDecimal32(settings.at("flatWorkerCount"));
    const std::string &unbranched = settings.at("unbranchedSegments");
    const auto varyBranchedSegmentCount =
            ParseBoolean(settings.at("varyBranchedSegmentCount"));
    const auto autoPromoteBest = ParseBoolean(settings.at("autoPromoteBest"));
    const auto collectAttempts = ParseCollectAttempts(settings);
    const std::string &distribution =
            settings.at("branchedSegmentDistribution");
    const auto itemKeepPercent =
            ParseUnsignedDecimal32(settings.at("itemKeepPercent"));
    const std::string &choice = settings.at("segmentChoice");
    const auto migrationSeconds =
            ParseUnsignedDecimal32(settings.at("migrationSeconds"));
    const auto repeatImprovedSegments =
            ParseUnsignedDecimal32(settings.at("repeatImprovedSegments"));
    if (!segmentCount || !leafCount || !branchedSegmentCount ||
        !varyBranchedSegmentCount || !flatWorkerCount || !autoPromoteBest || !collectAttempts ||
        !itemKeepPercent || !migrationSeconds || !repeatImprovedSegments ||
        (unbranched != "draw" && unbranched != "keep") ||
        (distribution != "uniform" && distribution != "geometric") ||
        (choice != "random" && choice != "bandit" && choice != "late") ||
        *segmentCount < kMinimumTreeSegmentCount ||
        *segmentCount > kMaximumTreeSegmentCount ||
        *leafCount > kMaximumTreeLeafCount ||
        *branchedSegmentCount > *segmentCount ||
        *flatWorkerCount > kMaximumTreeFlatWorkerCount ||
        *itemKeepPercent == 0u || *itemKeepPercent > 100u) {
        return std::nullopt;
    }
    TreeSearchSettings parsed;
    parsed.segmentCount = *segmentCount;
    parsed.leafCount = *leafCount;
    parsed.branchedSegmentCount = *branchedSegmentCount;
    parsed.varyBranchedSegmentCount = *varyBranchedSegmentCount;
    parsed.keepUnbranchedSegments = unbranched == "keep";
    parsed.flatWorkerCount = *flatWorkerCount;
    parsed.autoPromoteBest = *autoPromoteBest;
    parsed.collectAttempts = *collectAttempts;
    parsed.geometricBranchedSegmentCount = distribution == "geometric";
    parsed.itemKeepPercent = *itemKeepPercent;
    parsed.segmentChoice = choice == "bandit"
            ? TreeSegmentChoice::Bandit
            : choice == "late" ? TreeSegmentChoice::Late
                               : TreeSegmentChoice::Random;
    parsed.migrationSeconds = *migrationSeconds;
    parsed.repeatImprovedSegments = *repeatImprovedSegments;
    return parsed;
}

std::uint64_t MixBits(std::uint64_t value) {
    value += 0x9e3779b97f4a7c15ull;
    value = (value ^ (value >> 30u)) * 0xbf58476d1ce4e5b9ull;
    value = (value ^ (value >> 27u)) * 0x94d049bb133111ebull;
    return value ^ (value >> 31u);
}

struct BestIteration {
    std::optional<EvaluationSample> evaluation;
    SearchWinnerSource source = SearchWinnerSource::Baseline;
    std::optional<std::uint64_t> iterationIndex;
    std::size_t mutationCount = 0u;
    PhysicsSandboxStateView view;
    std::optional<PhysicsSandboxState> snapshot;
    std::vector<PhysicsSandboxInputEvent> inputs;
};

// Observation state carried along one root-to-leaf path. Branching clones
// it, so every leaf sees exactly the timeline a flat attempt would see.
struct Branch {
    std::unique_ptr<IterationEvaluationSession> session;
    PhysicsSandboxStateView state;
    std::vector<PhysicsSandboxInputEvent> inputs;
    std::optional<EvaluationSample> cumulativeSample;
    PhysicsSandboxStateView cumulativeView;
    bool completed = false;
    // Targets compared at the end: the session has a sample.
    bool accumulated = false;
    // The state has only what drivenTicks_ have of it.
    bool isPassed = false;
    // The session missed ticks that passed (MissesTicks): since the first of
    // them, those that a condition ruled out.
    bool hasMissed = false;
    std::uint64_t firstMissedMs = 0u;
    std::vector<std::uint64_t> ruledOutMs;
    // (none missed since, but the session's memory is still unknown)
    bool owesMemory = false;

    Branch Clone() const {
        return {session->Clone(),
                state,
                inputs,
                cumulativeSample,
                cumulativeView,
                completed,
                accumulated,
                isPassed,
                hasMissed,
                firstMissedMs,
                ruledOutMs,
                owesMemory};
    }
};

// Only instantiated for searches with always/once rules. Ordinary Tree
// keeps its original branch size and hot loop.
struct WindowedBranch : Branch {
    ConditionWindowState windows;
    bool evaluatorFinished = false;

    WindowedBranch Clone() const {
        return {Branch::Clone(), windows, evaluatorFinished};
    }
};

// Ticks that run back to back before somebody looks at them.
constexpr std::int64_t kTicksAtOnce = 64;
// A state is kept for the next children where it saves them this many ticks.
constexpr std::int64_t kFewestSharedTicks = 16;

// Items each pass anchors in one segment, indexed [pass][slot].
using SegmentAllocation = std::vector<std::vector<std::uint32_t>>;

template<bool Windowed>
class TreeSearchRun final {
    using Branch = std::conditional_t<Windowed, WindowedBranch, ::forevertas::Branch>;
public:
    TreeSearchRun(const SearchExecutionContext &context,
                  TreeSearchSettings settings,
                  std::chrono::steady_clock::time_point started)
        : context_(context),
          sandbox_(context.sandbox),
          tick_(context.tickDurationMs),
          settings_(settings),
          collections_{settings.autoPromoteBest ? settings.collectAttempts : 0u},
          started_(started),
          lastImprovementTimeSeconds_(context.searchStartedTimeSeconds),
          attemptLocalWindows_(Windowed && context.condition->WindowsUseAttemptContext()),
          lastLiveReport_(started - std::chrono::milliseconds(100)) {}

    SearchResult Execute();

private:
    void Simulate(Branch &branch, std::int64_t targetTimeMs);
    void SimulatePrefix(Branch &branch, std::int64_t targetTimeMs);
    const PhysicsSandboxStateView &AdvanceTick(Branch &branch, const char *operation, bool passes = false);
    // Whether the branch's ticks run back to back now, with only some of each
    // tick's state to look at (PhysicsSandboxTicks).
    bool OnlyDrives() const {
        return NeedsNoContactChecks() ||
                (mayOnlyDrive_ && source_ == SearchWinnerSource::Mutation && best_.evaluation.has_value());
    }
    bool NeedsNoContactChecks() const {
        return mayPassTogether_ && source_ == SearchWinnerSource::Mutation && best_.evaluation &&
                context_.evaluator.ReadsDriveOnlyAgainst(*best_.evaluation);
    }
    // The next ticks up to a count, back to back.
    void DriveTicks(const Branch &branch, std::size_t count, const char *operation);
    // The sandbox and the branch's whole state at the tick that is observed.
    void ReturnToTick(Branch &branch);
    // The sandbox at a tick of the branch, from its attempt's start.
    PhysicsSandboxStateView RunToTick(const Branch &branch, std::uint64_t timeMs);
    // The tick reached, after ticks that the session missed.
    std::optional<EvaluationSample> ObserveAgain(Branch &branch);
    void AccumulateTick(Branch &branch);
    void Record(bool on) {
        if (!recordsContactChecks_ || on == isRecording_) return;
        sandbox_.SetRecordContactChecks(on);
        isRecording_ = on;
    }
    void ObserveTick(Branch &branch);
    void SkipWorseTicks(Branch &branch);
    void ObserveWindowedTick(Branch &branch);
    std::int64_t ObservationStart() const {
        if constexpr (Windowed) return observationStartMs_;
        return plan_.startTimeMs;
    }
    std::int64_t ExecutionEnd() const {
        if constexpr (Windowed) return std::max(plan_.endTimeMs, conditionEndMs_);
        return plan_.endTimeMs;
    }
    void RecordBest(const EvaluationSample &sample,
                    const Branch &branch,
                    const PhysicsSandboxStateView &view,
                    double currentTimeSeconds);
    void FinishAttempt(Branch &branch);
    void FinishLeaf(Branch &branch);
    bool RunTree();
    void SelectBranchedSegments(std::vector<std::size_t> &active,
                                std::size_t count,
                                std::uint64_t random) const;
    void RecordTreeOutcome(bool improved);
    void Expand(std::size_t segmentIndex, Branch &branch);
    std::optional<MutationWindowPatch> DrawSegment(
            std::size_t segmentIndex,
            const Branch &parent,
            std::uint64_t parentGeneration,
            std::unordered_multimap<std::uint64_t,
                                    std::vector<PhysicsSandboxInputEvent>>
                    &siblings);
    std::uint64_t NextDrawIndex();
    void ReportLive(bool force);
    std::optional<std::vector<PhysicsSandboxInputEvent>> NextBase();
    // In a pool that ranks attempts in ID order (attemptCompleted), the next
    // attempt's ID: taken when its first tick is observed, so no other
    // attempt waits for a leaf that was never drawn.
    bool ClaimsPerAttempt() const {
        return source_ == SearchWinnerSource::Mutation && !attemptLocalWindows_ && context_.control &&
                context_.control->claimIterations && context_.control->attemptCompleted;
    }
    void ClaimAttempt() {
        if (claimHeld_ || !ClaimsPerAttempt()) return;
        attemptIndex_ = context_.control->claimIterations(1u);
        claimHeld_ = true;
    }
    // An ID the tree's shared ticks took and no leaf used.
    void ReleaseAttempt() {
        if (!claimHeld_) return;
        claimHeld_ = false;
        context_.control->attemptCompleted(attemptIndex_, std::nullopt);
    }
    std::uint64_t ConditionIterations() const {
        return source_ == SearchWinnerSource::Baseline
                ? (context_.control ? context_.control->verifyWindowOrdinal.value_or(0u) : 0u)
                : attemptIndex_ + 1u;
    }

    const SearchExecutionContext &context_;
    PhysicsSandbox &sandbox_;
    const std::uint32_t tick_;
    const TreeSearchSettings settings_;
    const AttemptCollections collections_;
    const std::chrono::steady_clock::time_point started_;

    EvaluationPlan plan_;
    std::int64_t earliestMutationTimeMs_ = 0;
    std::int64_t lastPatchTimeMs_ = 0;
    std::optional<PhysicsSandboxState> branchState_;
    PhysicsSandboxStateView branchView_;
    std::vector<PhysicsSandboxInputEvent> originalBaselineInputs_;
    std::vector<PhysicsSandboxInputEvent> mutationBaselineInputs_;
    std::vector<MutationTimeRange> segments_;
    std::uint64_t targetLeafCount_ = 1u;

    // Per-tree state.
    std::vector<PhysicsSandboxInputEvent> treeBaseInputs_;
    std::vector<SegmentAllocation> allocations_;
    std::vector<std::uint64_t> branchCounts_;
    bool abandonTree_ = false;
    // The collection the next attempt belongs to (attempt_collections.h).
    std::optional<std::uint64_t> collection_;
    std::optional<std::uint64_t> sharedRevision_;
    bool improvedInTree_ = false;

    SearchWinnerSource source_ = SearchWinnerSource::Baseline;
    BestIteration best_;
    std::uint64_t iterations_ = 0u;
    std::uint64_t evaluatorCalls_ = 0u;
    std::uint64_t mutationImprovementCount_ = 0u;
    std::uint64_t totalMutationCount_ = 0u;
    std::optional<std::chrono::steady_clock::duration>
            lastImprovementElapsed_;
    double lastImprovementTimeSeconds_ = 0.0;
    const bool attemptLocalWindows_;
    std::shared_ptr<WindowClockEvidence> activeClock_;
    std::shared_ptr<const WindowClockEvidence> bestClock_;
    std::chrono::steady_clock::time_point lastLiveReport_;

    std::uint64_t indexStride_ = 1u;
    std::uint64_t attemptIndex_ = 0u;
    bool claimHeld_ = false;
    std::uint64_t drawCount_ = 0u;
    std::uint64_t drawOffset_ = 0u;
    std::uint64_t generation_ = 0u;
    bool pruneRedundantAnalogInsertions_ = false;

    // Strategy state carried across trees.
    std::uint32_t escalationLevel_ = 1u;
    std::uint32_t stalledTrees_ = 0u;
    std::vector<std::size_t> branchedThisTree_;
    std::vector<std::uint64_t> segmentTrees_;
    std::vector<std::uint64_t> segmentWins_;
    std::uint64_t banditTrees_ = 0u;
    std::uint32_t repeatTrees_ = 0u;
    std::vector<std::size_t> improvedSegments_;
    std::int64_t observationStartMs_ = 0;
    std::optional<PhysicsSandboxStateView> previousState_;
    std::uint32_t observedTicks_ = 0u;
    // Otherwise nothing reads the time but the improvements' own.
    bool readsClock_ = true;
    // Contact checks of the ticks that a target may read them of.
    bool recordsContactChecks_ = false;
    bool isRecording_ = true;
    std::int64_t conditionEndMs_ = 0;
    // An attempt's result depends on its inputs and the best to beat alone.
    bool mayRepeat_ = false;
    bool mayOnlyDrive_ = false;
    // Where contact checks are read, only the ticks that pass without them do.
    bool mayPassTogether_ = false;
    forevervalidator::experimental::PhysicsSandboxTicks drivenTicks_;
    FinishTimesSought finishTimes_{sandbox_};
    std::size_t drivenTick_ = 0u;
    std::size_t drivenTickCount_ = 0u;
    MissedTicks missedTicks_;
    bool arePassed_ = true;
    LatelyKept lately_;
    // Where the branch that is simulated goes on to.
    std::int64_t driveUntilMs_ = 0;
    std::uint64_t improvements_ = 0u;
};

template<bool Windowed>
std::uint64_t TreeSearchRun<Windowed>::NextDrawIndex() {
    // Random streams stay unique across interleaved CPU workers.
    if (drawCount_ > (std::numeric_limits<std::uint64_t>::max() -
                      drawOffset_) / indexStride_) {
        throw std::overflow_error("tree draw sequence exhausted");
    }
    return drawOffset_ + drawCount_++ * indexStride_;
}

template<bool Windowed>
void TreeSearchRun<Windowed>::ReportLive(bool force) {
    const auto now = std::chrono::steady_clock::now();
    if (!force && now - lastLiveReport_ < std::chrono::milliseconds(100)) {
        return;
    }
    lastLiveReport_ = now;
    const SearchRunControl *control = context_.control;
    if (control == nullptr) {
        return;
    }
    if (control->statisticsChanged) {
        control->statisticsChanged({iterations_, now - started_});
    }
    if (!control->liveChanged || !best_.evaluation) {
        return;
    }
    control->liveChanged({
            best_.source,
            best_.iterationIndex,
            best_.mutationCount,
            best_.evaluation->score,
            best_.evaluation->timeMs,
            best_.evaluation->description,
            best_.view,
            best_.inputs,
            iterations_,
            evaluatorCalls_,
            mutationImprovementCount_,
            totalMutationCount_,
            now - started_,
            lastImprovementElapsed_,
            {},
            best_.evaluation->objectiveScores,
            best_.evaluation->metricValues});
}

template<bool Windowed>
void TreeSearchRun<Windowed>::RecordBest(const EvaluationSample &sample,
                               const Branch &branch,
                               const PhysicsSandboxStateView &view,
                               double currentTimeSeconds) {
    ++improvements_;
    bestClock_ = activeClock_;
    best_.evaluation = sample;
    best_.source = source_;
    best_.iterationIndex = source_ == SearchWinnerSource::Mutation
            ? std::optional<std::uint64_t>(attemptIndex_)
            : std::nullopt;
    best_.view = view;
    const bool isDriveOnly = OnlyDrives() && (Windowed || context_.evaluator.CompareAtEndOnly());
    if (Windowed || isDriveOnly || view.timeMs != branch.state.timeMs) {
        // A winning observation can precede qualification, the attempt's end
        // (a custom target's) and even later edits. Rebuild only the accepted
        // winner on its full final input trace instead of capturing a sandbox
        // state for every provisional sample (most of those could never
        // become improvements).
        const auto end = Require(sandbox_.CaptureState(), "capturing qualified leaf");
        const auto root = Require(sandbox_.RestoreState(*branchState_),
                                  "restoring qualified leaf's initial state");
        Require(sandbox_.ReplaceInputs(branch.inputs),
                "applying qualified leaf's full input trace");
        const auto scored = AdvanceTo(sandbox_, root.timeMs, view.timeMs, tick_, context_.control);
        if (isDriveOnly) best_.view = scored;
        else if (!SameState(scored, view))
            throw std::runtime_error("qualified leaf does not reproduce its scoring tick");
        best_.snapshot = Require(sandbox_.CaptureState(), "capturing qualified scoring tick");
        Require(sandbox_.RestoreState(end), "restoring qualified leaf");
    } else {
        best_.snapshot = Require(sandbox_.CaptureState(),
                                 "capturing improved state");
    }
    best_.inputs = branch.inputs;
    best_.mutationCount = source_ == SearchWinnerSource::Mutation
            ? EffectiveInputChangeCount(originalBaselineInputs_,
                                        best_.inputs)
            : 0u;
    if (source_ == SearchWinnerSource::Mutation) {
        ++mutationImprovementCount_;
        lastImprovementElapsed_ = std::chrono::steady_clock::now() - started_;
        lastImprovementTimeSeconds_ = currentTimeSeconds;
        improvedInTree_ = true;
        ReportLive(true);
    } else {
        ReportLive(false);
    }
}

// Gives the state before the tick; the next call replaces it.
template<bool Windowed>
const PhysicsSandboxStateView &TreeSearchRun<Windowed>::AdvanceTick(
        Branch &branch, const char *operation, bool passes) {
    if (branch.isPassed && !passes) {
        if (drivenTick_ != drivenTickCount_) {
            ReturnToTick(branch);
            Record(true);
        } else {
            branch.state = Require(sandbox_.ReadState(), "reading the state reached");
        }
    }
    branch.isPassed = false;
    previousState_ = branch.state;
    if (mayPassTogether_ && passes) {
        if (drivenTick_ == drivenTickCount_) {
            if (branch.session->MissesTicks() && lately_.Wants(branch.state.timeMs, tick_))
                lately_.Keep(Require(sandbox_.CaptureState(), "capturing attempt state"), branch.state.timeMs);
            DriveTicks(branch, branch.session->TicksWithoutImprovement(branch.state, *best_.evaluation), operation);
        }
        if (drivenTick_ != drivenTickCount_) {
            drivenTicks_.Read(drivenTick_++, branch.state);
            branch.isPassed = true;
            return *previousState_;
        }
    }
    if (OnlyDrives()) {
        if (drivenTick_ == drivenTickCount_) DriveTicks(branch, static_cast<std::size_t>(kTicksAtOnce), operation);
        drivenTicks_.Read(drivenTick_++, branch.state);
    } else {
        Require(sandbox_.AdvanceTicks(1u, branch.state), operation);
    }
    return *previousState_;
}

template<bool Windowed>
void TreeSearchRun<Windowed>::ReturnToTick(Branch &branch) {
    branch.state = RunToTick(branch, branch.state.timeMs);
}

template<bool Windowed>
PhysicsSandboxStateView TreeSearchRun<Windowed>::RunToTick(const Branch &branch, std::uint64_t timeMs) {
    drivenTick_ = drivenTickCount_ = 0u;
    finishTimes_.SeekAll();
    if (const LatelyKept::Kept *const from = lately_.Before(timeMs)) {
        Require(sandbox_.RestoreState(*from->state), "restoring attempt state");
        return AdvanceTo(sandbox_, from->timeMs, timeMs, tick_, context_.control);
    }
    Require(sandbox_.RestoreState(*branchState_), "restoring branch state");
    Require(sandbox_.ReplaceInputs(branch.inputs), "replacing tree segment inputs");
    return AdvanceTo(sandbox_, branchView_.timeMs, timeMs, tick_, context_.control);
}

template<bool Windowed>
std::optional<EvaluationSample> TreeSearchRun<Windowed>::ObserveAgain(Branch &branch) {
    const std::uint64_t reachedMs = branch.state.timeMs;
    std::optional<EvaluationSample> sample;
    if (!branch.owesMemory) branch.session->KeepMemory();
    for (std::uint64_t count = 4u;; count *= 8u) {
        const bool isAll = reachedMs <= branch.firstMissedMs + count * tick_;
        const std::uint64_t firstMs = isAll ? branch.firstMissedMs : reachedMs - count * tick_;
        if (isAll) branch.session->RecallMemory();
        else branch.session->ForgetMemory();
        Record(false);
        branch.state = RunToTick(branch, firstMs - tick_);
        Record(true);
        for (std::uint64_t timeMs = firstMs; timeMs <= reachedMs; timeMs += tick_) {
            previousState_ = branch.state;
            Require(sandbox_.AdvanceTicks(1u, branch.state), "advancing evaluation tick");
            if (std::find(branch.ruledOutMs.begin(), branch.ruledOutMs.end(), timeMs) == branch.ruledOutMs.end())
                sample = branch.session->ObserveForImprovement(previousState_, branch.state, *best_.evaluation);
        }
        missedTicks_.repeated += (reachedMs - firstMs) / tick_ + 1u;
        if (isAll || !branch.session->IsUnsure()) break;
    }
    branch.hasMissed = branch.isPassed = false;
    branch.owesMemory = branch.session->IsMemoryUnknown();
    return sample;
}

template<bool Windowed>
void TreeSearchRun<Windowed>::DriveTicks(const Branch &branch, std::size_t count, const char *operation) {
    drivenTick_ = drivenTickCount_ = 0u;
    if (count == 0u) return;
    const std::int64_t left = (driveUntilMs_ - static_cast<std::int64_t>(branch.state.timeMs)) / tick_;
    count = std::min(count, static_cast<std::size_t>(std::clamp<std::int64_t>(left, 1, kTicksAtOnce)));
    Require(sandbox_.AdvanceTicks(static_cast<std::uint32_t>(count), drivenTicks_), operation);
    drivenTickCount_ = count;
}

// For targets compared at an attempt's end only: FinishAttempt reads the rest.
template<bool Windowed>
void TreeSearchRun<Windowed>::AccumulateTick(Branch &branch) {
    const std::optional<double> sampleMs = branch.session->Accumulate(previousState_, branch.state);
    if (!sampleMs) return;
    // the state where the best was reached, which a later tick can still report
    if (!branch.accumulated || *sampleMs == static_cast<double>(branch.state.timeMs)) {
        branch.cumulativeView = branch.state;
    }
    branch.accumulated = true;
}

template<bool Windowed>
void TreeSearchRun<Windowed>::ObserveTick(Branch &branch) {
    if constexpr (Windowed) {
        ObserveWindowedTick(branch);
        return;
    }
    // (asked for under a lock that all threads share)
    if (observedTicks_++ % 32u == 0u) CheckCancellation(context_.control);
    const bool needsNoContactChecks = NeedsNoContactChecks();
    const bool passes = recordsContactChecks_ && !needsNoContactChecks && source_ == SearchWinnerSource::Mutation && best_.evaluation &&
            !context_.evaluator.CompareAtEndOnly() &&
            (branch.hasMissed || ((!branch.session->MissesTicks() || (mayPassTogether_ && arePassed_)) &&
                                  !branch.session->MayImproveNext(branch.state, *best_.evaluation)));
    Record(!passes && !needsNoContactChecks && drivenTick_ == drivenTickCount_);
    const PhysicsSandboxStateView &previous = AdvanceTick(branch, "advancing evaluation tick", passes);
    if (branch.state.raceGivenUp) {
        // This tick and all later ones count for nothing.
        branch.completed = true;
        return;
    }
    const double currentTimeSeconds = readsClock_ ? WallClockSeconds() : 0.0;
    const ConditionExecutionContext executionContext{
            ConditionIterations(),
            lastImprovementTimeSeconds_,
            context_.searchStartedTimeSeconds,
            currentTimeSeconds};
    branch.session->SetExecutionContext(executionContext);
    const bool eligible = context_.condition == nullptr ||
            context_.condition->Evaluate(
                    previous, branch.state, executionContext);
    if (!eligible) branch.session->ObserveRejectedTick(previous, branch.state);
    if (eligible) ++evaluatorCalls_;
    const bool passed = passes &&
            !branch.session->MissedImprovement(previous, branch.state, *best_.evaluation);
    if ((branch.hasMissed || branch.owesMemory) && !eligible) branch.ruledOutMs.push_back(branch.state.timeMs);
    if (passed && eligible && branch.session->MissesTicks()) {
        if (!branch.hasMissed) {
            branch.hasMissed = true;
            if (!branch.owesMemory) {
                branch.firstMissedMs = branch.state.timeMs;
                branch.ruledOutMs.clear();
            }
        }
        ++missedTicks_.passed;
    }
    if (passes && !passed && !branch.hasMissed) {
        // The tick again, with its contact checks.
        previousState_ = RunToTick(branch, previous.timeMs);
        branch.isPassed = false;
        Record(true);
        Require(sandbox_.AdvanceTicks(1u, branch.state), "advancing evaluation tick");
    }
    const bool compareAtEnd = context_.evaluator.CompareAtEndOnly();
    if (compareAtEnd && eligible) AccumulateTick(branch);
    const bool owedMemory = branch.owesMemory && !branch.hasMissed && eligible && !passed;
    std::optional<EvaluationSample> sample = !eligible || compareAtEnd || passed
            ? std::nullopt
            : branch.hasMissed && !needsNoContactChecks
            ? ObserveAgain(branch)
            : best_.evaluation
            ? branch.session->ObserveForImprovement(previousState_, branch.state, *best_.evaluation)
            : branch.session->Observe(previousState_, branch.state);
    if (owedMemory && !needsNoContactChecks) {
        if (branch.session->IsUnsure()) sample = ObserveAgain(branch);
        else branch.owesMemory = branch.session->IsMemoryUnknown();
    }
    if (sample) {
        if (!std::isfinite(sample->score) || !std::isfinite(sample->timeMs)) {
            throw std::runtime_error(
                    "iteration evaluator returned a non-finite result");
        }
        if (!best_.evaluation ||
            ImprovesSearchResult(context_.evaluator,
                                 *sample,
                                 branch.inputs.size(),
                                 *best_.evaluation,
                                 best_.inputs.size())) {
            if (needsNoContactChecks) {
                // (the best's state has them)
                RunToTick(branch, previousState_->timeMs);
                Record(true);
                Require(sandbox_.AdvanceTicks(1u, branch.state), "advancing evaluation tick");
            } else if (OnlyDrives()) ReturnToTick(branch);
            RecordBest(*sample, branch, branch.state, readsClock_ ? currentTimeSeconds : WallClockSeconds());
        }
    }
    // A complete session has consumed every sample this attempt can give.
    if (branch.state.raceCompleted || branch.session->IsComplete()) {
        branch.completed = true;
    }
    if (source_ == SearchWinnerSource::Mutation && best_.evaluation) {
        // Later samples cannot beat the incumbent on this target, so the
        // attempt ends exactly as it would have without improving.
        if (const std::optional<double> latest =
                    context_.evaluator.LatestImprovingTimeMs(
                            *best_.evaluation)) {
            const double ticks = std::ceil(*latest / tick_);
            if (static_cast<double>(branch.state.timeMs) >= ticks * tick_) {
                branch.completed = true;
            }
        }
    }
}

// Without conditions all that a worse tick leaves is its count. The last tick
// of the batch has the checks after it.
template<bool Windowed>
void TreeSearchRun<Windowed>::SkipWorseTicks(Branch &branch) {
    if (branch.completed || drivenTick_ + 1u >= drivenTickCount_ || context_.condition != nullptr ||
        recordsContactChecks_ || !OnlyDrives() || context_.evaluator.CompareAtEndOnly()) {
        return;
    }
    const std::size_t worse = branch.session->WorseTicks(
            drivenTicks_, drivenTick_, drivenTickCount_ - 1u, *best_.evaluation);
    if (worse == 0u) return;
    drivenTick_ += worse;
    drivenTicks_.Read(drivenTick_ - 1u, branch.state);
    evaluatorCalls_ += worse;
    if (observedTicks_ % 32u + worse >= 32u) CheckCancellation(context_.control);
    observedTicks_ += static_cast<std::uint32_t>(worse);
}

template<bool Windowed>
void TreeSearchRun<Windowed>::ObserveWindowedTick(Branch &branch) {
    // (asked for under a lock that all threads share)
    if (observedTicks_++ % 32u == 0u) CheckCancellation(context_.control);
    Record(true);
    const PhysicsSandboxStateView &previous = AdvanceTick(branch, "advancing windowed evaluation tick");
    if (branch.state.raceGivenUp) {
        // This tick and all later ones count for nothing.
        branch.completed = true;
        return;
    }
    const double currentTimeSeconds = readsClock_ ? WallClockSeconds() : 0.0;
    ConditionExecutionContext executionContext{
            ConditionIterations(), lastImprovementTimeSeconds_,
            context_.searchStartedTimeSeconds, currentTimeSeconds};
    if (context_.control && context_.control->verifyWindowClock)
        context_.control->verifyWindowClock->apply(branch.state.timeMs,executionContext);
    if (activeClock_) activeClock_->record(branch.state.timeMs,executionContext);
    const bool eligible = context_.condition->Tick(
            previous, branch.state, executionContext, branch.windows);
    if (branch.windows.failed) {
        branch.completed = true;
        return;
    }
    const auto timeMs = static_cast<std::int64_t>(branch.state.timeMs);
    if (!branch.evaluatorFinished &&
        timeMs >= plan_.startTimeMs && timeMs <= plan_.endTimeMs) {
        branch.session->SetExecutionContext(executionContext);
        if (!eligible) branch.session->ObserveRejectedTick(previous, branch.state);
        if (eligible) {
            ++evaluatorCalls_;
            if (context_.evaluator.CompareAtEndOnly()) {
                AccumulateTick(branch);
            } else if (const auto sample = branch.session->Observe(previousState_, branch.state)) {
                if (!std::isfinite(sample->score) || !std::isfinite(sample->timeMs))
                    throw std::runtime_error("iteration evaluator returned a non-finite result");
                if (!branch.cumulativeSample ||
                    ImprovesSearchResult(context_.evaluator, *sample, branch.inputs.size(),
                                         *branch.cumulativeSample, branch.inputs.size())) {
                    branch.cumulativeView = branch.state;
                    branch.cumulativeSample = sample;
                }
            }
        }
        branch.evaluatorFinished = branch.session->IsComplete();
    }
    if (timeMs >= plan_.endTimeMs) branch.evaluatorFinished = true;
    // A target can stop observing before the latest window is settled.
    branch.completed = branch.state.raceCompleted ||
            (branch.evaluatorFinished && timeMs >= conditionEndMs_);
}

template<bool Windowed>
void TreeSearchRun<Windowed>::Simulate(Branch &branch, std::int64_t targetTimeMs) {
    drivenTick_ = drivenTickCount_ = 0u;
    driveUntilMs_ = targetTimeMs;
    lately_.Clear();
    if (OnlyDrives()) finishTimes_.SeekBetter(context_.evaluator, *best_.evaluation, !Windowed);
    if (!Windowed && (OnlyDrives() || (mayPassTogether_ && source_ == SearchWinnerSource::Mutation && best_.evaluation))) {
        if (const std::optional<double> latest = context_.evaluator.LatestImprovingTimeMs(*best_.evaluation)) {
            const double latestMs = std::ceil(*latest / tick_) * tick_;
            if (latestMs < static_cast<double>(driveUntilMs_)) driveUntilMs_ = static_cast<std::int64_t>(latestMs);
        }
    }
    while (!branch.completed &&
           static_cast<std::int64_t>(branch.state.timeMs) < targetTimeMs) {
        const std::int64_t currentTimeMs =
                static_cast<std::int64_t>(branch.state.timeMs);
        if (currentTimeMs + tick_ < ObservationStart()) {
            // Ticks before the first target or condition window are unobserved.
            Record(false);
            branch.state = AdvanceTo(
                    sandbox_,
                    currentTimeMs,
                    std::min<std::int64_t>(targetTimeMs,
                                           ObservationStart() - tick_),
                    tick_,
                    context_.control);
            continue;
        }
        ClaimAttempt();
        ObserveTick(branch);
        if constexpr (!Windowed) SkipWorseTicks(branch);
    }
    finishTimes_.SeekAll();
}

template<bool Windowed>
void TreeSearchRun<Windowed>::SimulatePrefix(Branch &branch, std::int64_t targetTimeMs) {
    if constexpr (Windowed) {
        if (attemptLocalWindows_) {
            // Grow the ordinary search tree, but share physics only. No
            // evaluator session, sample, failure, or Once bit belongs to a
            // leaf until that leaf has an attempt index and its own clock.
            if (!branch.completed) {
                branch.state = AdvanceTo(sandbox_, branch.state.timeMs, targetTimeMs,
                                          tick_, context_.control);
                branch.completed = branch.state.raceCompleted || branch.state.raceGivenUp;
            }
            return;
        }
    }
    Simulate(branch, targetTimeMs);
}

template<bool Windowed>
void TreeSearchRun<Windowed>::FinishAttempt(Branch &branch) {
    if (branch.accumulated) {
        branch.cumulativeSample = branch.session->Accumulated();
        if (!std::isfinite(branch.cumulativeSample->score) || !std::isfinite(branch.cumulativeSample->timeMs)) {
            throw std::runtime_error("iteration evaluator returned a non-finite result");
        }
    }
    if constexpr (Windowed) {
        if (!context_.condition->Met(branch.windows)) {
            branch.cumulativeSample.reset();
        }
    }
    const bool isDriveOnly = OnlyDrives();
    if (branch.cumulativeSample &&
        (!best_.evaluation ||
         ImprovesSearchResult(context_.evaluator,
                              *branch.cumulativeSample,
                              branch.inputs.size(),
                              *best_.evaluation,
                              best_.inputs.size()))) {
        RecordBest(*branch.cumulativeSample, branch, branch.cumulativeView, WallClockSeconds());
    }
    const SearchRunControl *control = context_.control;
    if (control != nullptr && control->attemptCompleted) {
        std::optional<SearchLiveUpdate> attempt;
        if (branch.cumulativeSample &&
            (source_ != SearchWinnerSource::Mutation || !control->mayBecomeBest ||
             control->mayBecomeBest(*branch.cumulativeSample, branch.inputs.size()))) {
            if (isDriveOnly) {
                // The whole state it was reached at.
                Require(sandbox_.RestoreState(*branchState_), "restoring branch state");
                Require(sandbox_.ReplaceInputs(branch.inputs), "replacing tree segment inputs");
                branch.cumulativeView = AdvanceTo(sandbox_, branchView_.timeMs, branch.cumulativeView.timeMs, tick_,
                                                  context_.control);
            }
            attempt.emplace();
            attempt->windowClock = activeClock_;
            attempt->winnerSource = source_;
            attempt->winningIterationIndex =
                    source_ == SearchWinnerSource::Mutation
                    ? std::optional<std::uint64_t>(attemptIndex_)
                    : std::nullopt;
            attempt->winningMutationCount =
                    source_ == SearchWinnerSource::Mutation
                    ? EffectiveInputChangeCount(treeBaseInputs_,
                                                branch.inputs)
                    : 0u;
            attempt->bestScore = branch.cumulativeSample->score;
            attempt->bestEvaluationTimeMs = branch.cumulativeSample->timeMs;
            attempt->bestEvaluationDescription =
                    branch.cumulativeSample->description;
            attempt->bestState = branch.cumulativeView;
            attempt->bestInputs = branch.inputs;
            attempt->objectiveScores =
                    branch.cumulativeSample->objectiveScores;
            attempt->metricValues = branch.cumulativeSample->metricValues;
        }
        control->attemptCompleted(
                source_ == SearchWinnerSource::Mutation
                        ? std::optional<std::uint64_t>(attemptIndex_)
                        : std::nullopt,
                std::move(attempt));
    }
}

// While improvements are collected: the next attempt's base, when that
// attempt begins another collection.
template<bool Windowed>
std::optional<std::vector<PhysicsSandboxInputEvent>> TreeSearchRun<Windowed>::NextBase() {
    const SearchRunControl *const control = context_.control;
    // (a claimed number is known only while its attempt is made)
    const bool claims = iterations_ != 0u &&
            (ClaimsPerAttempt() || (attemptLocalWindows_ && control != nullptr && control->claimIterations));
    const std::uint64_t now = collections_.Of(claims ? attemptIndex_ + 1u : attemptIndex_);
    if (collection_ == now) return std::nullopt;
    collection_ = now;
    if (control != nullptr && control->collectedBase) return control->collectedBase(now, CollectedBest(best_));
    if (control != nullptr && control->promotedBaselineInputs) {
        if (auto shared = control->promotedBaselineInputs()) return shared;
    }
    if (best_.source != SearchWinnerSource::Mutation) return std::nullopt;
    return best_.inputs;
}

template<bool Windowed>
void TreeSearchRun<Windowed>::FinishLeaf(Branch &branch) {
    if constexpr (Windowed) {
        if (attemptLocalWindows_) {
            if (context_.control && context_.control->recordWindowClock)
                activeClock_=std::make_shared<WindowClockEvidence>();
            if (context_.control && context_.control->claimIterations)
                attemptIndex_ = context_.control->claimIterations(1u);
            Branch attempt;
            attempt.session = context_.evaluator.CreateSession();
            attempt.state = Require(sandbox_.RestoreState(*branchState_),
                                    "restoring attempt-local tree leaf");
            attempt.inputs = std::move(branch.inputs);
            Require(sandbox_.ReplaceInputs(attempt.inputs), "applying complete tree leaf inputs");
            branch = std::move(attempt);
        }
    }
    ClaimAttempt();   // (its last ticks may all be shared ones)
    Simulate(branch, ExecutionEnd());
    FinishAttempt(branch);
    arePassed_ = missedTicks_.ArePassed();
    ++iterations_;
    totalMutationCount_ +=
            EffectiveInputChangeCount(treeBaseInputs_, branch.inputs);
    if (claimHeld_) {
        claimHeld_ = false;
    } else {
        if (attemptIndex_ >
            std::numeric_limits<std::uint64_t>::max() - indexStride_) {
            throw std::overflow_error("iteration sequence exhausted");
        }
        attemptIndex_ += indexStride_;
    }
    ReportLive(false);

    if (StopRequested(context_.control) ||
        IterationLimitReached(context_.control, iterations_)) {
        abandonTree_ = true;
        return;
    }
    if (!settings_.autoPromoteBest) {
        return;
    }
    // Promotion restarts from the new best instead of finishing branches
    // that were grown from the previous baseline.
    if (collections_.On()) {
        if (std::optional<std::vector<PhysicsSandboxInputEvent>> base = NextBase();
            base && !SameInputs(*base, treeBaseInputs_)) {
            mutationBaselineInputs_ = std::move(*base);
            abandonTree_ = true;
        }
        return;
    }
    // (the shared best is asked for when there may be another)
    if (context_.control != nullptr && context_.control->promotedBaselineRevision) {
        const std::uint64_t revision = context_.control->promotedBaselineRevision();
        if (!improvedInTree_ && revision == sharedRevision_) return;
        sharedRevision_ = revision;
    }
    std::optional<std::vector<PhysicsSandboxInputEvent>> sharedBaseline;
    if (context_.control != nullptr &&
        context_.control->promotedBaselineInputs) {
        sharedBaseline = context_.control->promotedBaselineInputs();
    }
    if (sharedBaseline) {
        if (!SameInputs(*sharedBaseline, treeBaseInputs_)) {
            mutationBaselineInputs_ = std::move(*sharedBaseline);
            abandonTree_ = true;
        }
    } else if (improvedInTree_) {
        mutationBaselineInputs_ = best_.inputs;
        abandonTree_ = true;
    }
}

template<bool Windowed>
std::optional<MutationWindowPatch> TreeSearchRun<Windowed>::DrawSegment(
        std::size_t segmentIndex,
        const Branch &parent,
        std::uint64_t parentGeneration,
        std::unordered_multimap<std::uint64_t,
                                std::vector<PhysicsSandboxInputEvent>>
                &siblings) {
    const MutationTimeRange &range = segments_[segmentIndex];
    const MutationSegment segment{range, &allocations_[segmentIndex]};
    // A draw that repeats an earlier sibling would only repeat its leaves.
    constexpr std::size_t maximumDraws = 8u;
    for (std::size_t draw = 0u; draw < maximumDraws; ++draw) {
        MutationResult mutation = context_.mutator.Mutate(
                {parent.inputs,
                 NextDrawIndex(),
                 0u,
                 tick_,
                 range.minimumTimeMs,
                 true,
                 parentGeneration,
                 pruneRedundantAnalogInsertions_,
                 nullptr,
                 &segment});
        MutationWindowPatch patch;
        if (mutation.windowPatch) {
            patch = std::move(*mutation.windowPatch);
        } else {
            patch.minimumTimeMs = range.minimumTimeMs;
            patch.maximumTimeMs = lastPatchTimeMs_;
            for (const PhysicsSandboxInputEvent &event : mutation.inputs) {
                if (event.timeMs >= patch.minimumTimeMs &&
                    event.timeMs <= patch.maximumTimeMs) {
                    patch.events.push_back(event);
                }
            }
        }
        const std::int64_t horizonMs = context_.simulationHorizonMs;
        patch.minimumTimeMs = std::min(patch.minimumTimeMs, horizonMs);
        patch.maximumTimeMs = std::min(patch.maximumTimeMs, horizonMs);
        for (PhysicsSandboxInputEvent &event : patch.events) {
            event.timeMs = static_cast<std::int32_t>(
                    std::min<std::int64_t>(event.timeMs, horizonMs));
        }

        const std::uint64_t hash = HashInputs(patch.events);
        const auto [first, last] = siblings.equal_range(hash);
        const bool duplicate = std::any_of(
                first, last, [&](const auto &entry) {
                    return SameInputs(entry.second, patch.events);
                });
        if (!duplicate) {
            siblings.emplace(hash, patch.events);
            return patch;
        }
    }
    return std::nullopt;
}

template<bool Windowed>
void TreeSearchRun<Windowed>::Expand(std::size_t segmentIndex, Branch &branch) {
    if (segmentIndex == segments_.size() || branch.completed) {
        // A finished race cannot be changed by later segments, so the path
        // ends as one attempt.
        FinishLeaf(branch);
        return;
    }
    const MutationTimeRange &range = segments_[segmentIndex];
    const std::uint64_t branchCount = branchCounts_[segmentIndex];
    if (branchCount <= 1u) {
        // Every branch shares this simulation. Unbranched segments with
        // anchored items still apply one draw so each leaf keeps them.
        if (!allocations_[segmentIndex].empty()) {
            std::unordered_multimap<std::uint64_t,
                                    std::vector<PhysicsSandboxInputEvent>>
                    siblings;
            std::optional<MutationWindowPatch> patch = DrawSegment(
                    segmentIndex, branch, ++generation_, siblings);
            Require(sandbox_.ReplaceInputWindow(patch->minimumTimeMs,
                                                patch->maximumTimeMs,
                                                std::move(patch->events)),
                    "replacing tree segment inputs");
            branch.inputs = Require(sandbox_.ReadInputs(),
                                    "reading tree segment inputs");
        }
        SimulatePrefix(branch, range.maximumTimeMs);
        Expand(segmentIndex + 1u, branch);
        return;
    }

    const std::int64_t nodeTimeMs =
            static_cast<std::int64_t>(branch.state.timeMs);
    // States every child reaches before its first changed input, ordered
    // by time. Each child simulates the parent's timeline up to that input,
    // so later children resume from the latest such state instead of
    // repeating those ticks. Observed ticks are shared with the session as
    // they left it, while no attempt is better: every session observes
    // exactly the ticks of a full simulation.
    struct Shared {
        PhysicsSandboxState state;
        std::optional<Branch> observed;
        std::uint64_t evaluatorCalls = 0u;
        std::uint64_t improvements = 0u;
        std::size_t inputCount = 0u;
    };
    std::vector<Shared> prefix;
    prefix.push_back({Require(sandbox_.CaptureState(), "capturing tree node"), std::nullopt});
    const Branch parent = branch.Clone();
    const bool sharesObserved = !Windowed && mayRepeat_;
    // Every draw at this node reads the same parent inputs, so modifiers
    // may reuse what they derived from them.
    const std::uint64_t parentGeneration = ++generation_;
    std::unordered_multimap<std::uint64_t,
                            std::vector<PhysicsSandboxInputEvent>>
            siblings;
    bool atNode = true;
    for (std::uint64_t child = 0u;
         child < branchCount && !abandonTree_;
         ++child) {
        std::optional<MutationWindowPatch> patch =
                DrawSegment(segmentIndex, parent, parentGeneration, siblings);
        if (!patch) continue;
        const std::uint64_t evaluatorCallsBefore = evaluatorCalls_;
        const std::uint64_t improvementsBefore = improvements_;
        std::int64_t sharedUntilMs = std::min<std::int64_t>(
                {range.maximumTimeMs,
                 sharesObserved ? range.maximumTimeMs : ObservationStart() - tick_,
                 patch->maximumTimeMs - tick_});
        if (const std::optional<std::int64_t> changedMs =
                    FirstPatchedChangeMs(parent.inputs, *patch)) {
            sharedUntilMs = std::min(sharedUntilMs, *changedMs - tick_);
        }
        sharedUntilMs = std::max(sharedUntilMs, nodeTimeMs);
        // Replay controls may occur between physics ticks. Reuse only a
        // whole-tick prefix, before the first changed control; keep the
        // original event times and AdvanceTo's alignment check intact.
        sharedUntilMs -= (sharedUntilMs - nodeTimeMs) % tick_;
        auto resume = std::upper_bound(
                prefix.begin() + 1, prefix.end(), sharedUntilMs,
                [](std::int64_t timeMs, const Shared &shared) {
                    return timeMs <
                            static_cast<std::int64_t>(shared.state.View().timeMs);
                }) - 1;
        const std::size_t inputCount = sharesObserved ? InputCountAfterWindowPatch(parent.inputs, *patch) : 0u;
        while (resume->observed && (resume->improvements != improvements_ || inputCount < resume->inputCount)) {
            // There is another best to beat, or an equal score could beat it.
            resume = prefix.erase(resume) - 1;
        }
        const std::int64_t resumeTimeMs =
                static_cast<std::int64_t>(resume->state.View().timeMs);
        // The sandbox still holds the node state until the first child
        // runs; later children restore a shared state.
        Branch current = atNode ? std::move(branch) : parent.Clone();
        if (!atNode) {
            current.state = Require(sandbox_.RestoreState(resume->state),
                                    "restoring tree node");
            if (resume->observed) {
                ClaimAttempt();
                current = resume->observed->Clone();
                evaluatorCalls_ += resume->evaluatorCalls;
            }
        }
        atNode = false;
        if (resumeTimeMs > nodeTimeMs) {
            // Inputs before the resumed tick already match this child.
            patch->minimumTimeMs = resumeTimeMs + tick_;
            patch->events.erase(
                    patch->events.begin(),
                    std::lower_bound(
                            patch->events.begin(), patch->events.end(),
                            patch->minimumTimeMs,
                            [](const PhysicsSandboxInputEvent &event,
                               std::int64_t timeMs) {
                                return event.timeMs < timeMs;
                            }));
        }
        Require(sandbox_.ReplaceInputWindow(patch->minimumTimeMs,
                                            patch->maximumTimeMs,
                                            std::move(patch->events)),
                "replacing tree segment inputs");
        current.inputs = Require(sandbox_.ReadInputs(),
                                 "reading tree segment inputs");
        if (sharedUntilMs > resumeTimeMs) {
            const bool observes = sharedUntilMs >= ObservationStart();
            const std::int64_t unobservedMs = ObservationStart() - tick_;
            if (observes && resumeTimeMs < unobservedMs) {
                SimulatePrefix(current, unobservedMs);
                resume = prefix.insert(resume + 1,
                                       {Require(sandbox_.CaptureState(), "capturing shared tree state"),
                                        std::nullopt});
            }
            const std::int64_t startMs = static_cast<std::int64_t>(resume->state.View().timeMs);
            if (!observes || (sharedUntilMs - startMs >= kFewestSharedTicks * tick_ && !current.completed)) {
                SimulatePrefix(current, sharedUntilMs);
                // (an improvement in these ticks is this child's alone)
                if (!observes) {
                    prefix.insert(resume + 1,
                                  {Require(sandbox_.CaptureState(), "capturing shared tree state"), std::nullopt});
                } else if (!current.completed && improvements_ == improvementsBefore) {
                    prefix.insert(resume + 1,
                                  {Require(sandbox_.CaptureState(), "capturing shared tree state"), current.Clone(),
                                   evaluatorCalls_ - evaluatorCallsBefore, improvements_, current.inputs.size()});
                }
            }
        }
        SimulatePrefix(current, range.maximumTimeMs);
        Expand(segmentIndex + 1u, current);
    }
}

// Moves the chosen segments to the front of active.
template<bool Windowed>
void TreeSearchRun<Windowed>::SelectBranchedSegments(std::vector<std::size_t> &active,
                                           std::size_t count,
                                           std::uint64_t random) const {
    if (settings_.segmentChoice == TreeSegmentChoice::Bandit) {
        // Upper confidence bound on each segment's improvement rate.
        const double logTrees = std::log(static_cast<double>(banditTrees_) +
                                         2.0);
        std::vector<std::pair<double, std::size_t>> scored;
        for (const std::size_t segment : active) {
            const double trees = segment < segmentTrees_.size()
                    ? static_cast<double>(segmentTrees_[segment]) : 0.0;
            const double wins = segment < segmentWins_.size()
                    ? static_cast<double>(segmentWins_[segment]) : 0.0;
            random = MixBits(random);
            scored.emplace_back(
                    (wins + 1.0) / (trees + 2.0) +
                            std::sqrt(2.0 * logTrees / (trees + 1.0)) +
                            static_cast<double>(random % 1024u) * 1e-9,
                    segment);
        }
        std::sort(scored.begin(), scored.end(),
                  [](const auto &left, const auto &right) {
                      return left.first > right.first;
                  });
        for (std::size_t index = 0u; index < active.size(); ++index) {
            active[index] = scored[index].second;
        }
        return;
    }
    for (std::size_t index = 0u; index < count; ++index) {
        random = MixBits(random);
        std::size_t pick = index + random % (active.size() - index);
        if (settings_.segmentChoice == TreeSegmentChoice::Late) {
            // Weight each remaining segment by its position in the window.
            std::uint64_t total = 0u;
            for (std::size_t other = index; other < active.size(); ++other) {
                total += active[other] + 1u;
            }
            std::uint64_t ticket = random % total;
            for (pick = index; pick + 1u < active.size(); ++pick) {
                if (ticket < active[pick] + 1u) break;
                ticket -= active[pick] + 1u;
            }
        }
        std::swap(active[index], active[pick]);
    }
}

template<bool Windowed>
void TreeSearchRun<Windowed>::RecordTreeOutcome(bool improved) {
    if (improved && settings_.repeatImprovedSegments != 0u) {
        repeatTrees_ = settings_.repeatImprovedSegments;
        improvedSegments_ = branchedThisTree_;
    }
    if (settings_.escalateAfterTrees != 0u) {
        if (improved) {
            escalationLevel_ = 1u;
            stalledTrees_ = 0u;
        } else if (++stalledTrees_ >= settings_.escalateAfterTrees) {
            escalationLevel_ = std::min(escalationLevel_ * 2u,
                                        settings_.segmentCount);
            stalledTrees_ = 0u;
        }
    }
    if (settings_.segmentChoice == TreeSegmentChoice::Bandit) {
        if (segmentTrees_.size() < segments_.size()) {
            segmentTrees_.resize(segments_.size(), 0u);
            segmentWins_.resize(segments_.size(), 0u);
        }
        for (const std::size_t segment : branchedThisTree_) {
            ++segmentTrees_[segment];
            segmentWins_[segment] += improved ? 1u : 0u;
        }
        ++banditTrees_;
    }
}

template<bool Windowed>
bool TreeSearchRun<Windowed>::RunTree() {
    treeBaseInputs_ = mutationBaselineInputs_;
    abandonTree_ = false;
    improvedInTree_ = false;

    // One ordinary candidate fixes how many items each pass anchors in
    // every segment.
    std::vector<MutationAnchor> anchors;
    static_cast<void>(context_.mutator.Mutate(
            {treeBaseInputs_,
             NextDrawIndex(),
             0u,
             tick_,
             earliestMutationTimeMs_,
             false,
             ++generation_,
             pruneRedundantAnalogInsertions_,
             &anchors,
             nullptr}));
    if (settings_.itemKeepPercent < 100u && !anchors.empty()) {
        // Smaller candidates: keep each drawn item with a fixed chance.
        std::uint64_t random = MixBits(drawCount_ * 0x2545f4914f6cdd1dull ^
                                       drawOffset_);
        std::vector<MutationAnchor> kept;
        for (const MutationAnchor &anchor : anchors) {
            random = MixBits(random);
            if (random % 100u < settings_.itemKeepPercent) {
                kept.push_back(anchor);
            }
        }
        if (kept.empty()) {
            kept.push_back(anchors[MixBits(random) % anchors.size()]);
        }
        anchors = std::move(kept);
    }
    allocations_.assign(segments_.size(), {});
    for (const MutationAnchor &anchor : anchors) {
        // Items after the last observed tick cannot change any attempt.
        if (anchor.timeMs < segments_.front().minimumTimeMs ||
            anchor.timeMs > segments_.back().maximumTimeMs) {
            continue;
        }
        const auto segment = std::upper_bound(
                segments_.begin(), segments_.end(), anchor.timeMs,
                [](std::int64_t timeMs, const MutationTimeRange &range) {
                    return timeMs < range.minimumTimeMs;
                }) - 1;
        SegmentAllocation &allocation = allocations_[
                static_cast<std::size_t>(segment - segments_.begin())];
        if (allocation.size() <= anchor.passIndex) {
            allocation.resize(anchor.passIndex + 1u);
        }
        std::vector<std::uint32_t> &slots = allocation[anchor.passIndex];
        if (slots.size() <= anchor.slot) {
            slots.resize(anchor.slot + 1u, 0u);
        }
        ++slots[anchor.slot];
    }
    std::vector<std::size_t> branchedSegments;
    for (std::size_t index = 0u; index < segments_.size(); ++index) {
        if (!allocations_[index].empty()) branchedSegments.push_back(index);
    }
    if (branchedSegments.empty()) {
        // The drawn candidate changes nothing the target can observe.
        return false;
    }
    std::size_t branchedCount = settings_.branchedSegmentCount == 0u
            ? branchedSegments.size()
            : std::min<std::size_t>(branchedSegments.size(),
                                    settings_.branchedSegmentCount);
    const bool escalating = settings_.escalateAfterTrees != 0u;
    if (escalating) {
        branchedCount = std::min<std::size_t>(branchedSegments.size(),
                                              escalationLevel_);
    }
    std::vector<std::size_t> repeated;
    if (repeatTrees_ != 0u) {
        --repeatTrees_;
        for (const std::size_t segment : improvedSegments_) {
            if (!allocations_[segment].empty()) repeated.push_back(segment);
        }
    }
    if (!repeated.empty()) {
        // Refine the segments of the last improvement again.
        if (settings_.keepUnbranchedSegments) {
            for (const std::size_t segment : branchedSegments) {
                if (std::find(repeated.begin(), repeated.end(), segment) ==
                    repeated.end()) {
                    allocations_[segment].clear();
                }
            }
        }
        branchedSegments = repeated;
    } else if (branchedCount < branchedSegments.size() ||
               (settings_.varyBranchedSegmentCount && !escalating)) {
        // A random subset of the active segments branches; the others
        // apply one shared draw or keep the base inputs. The anchors seed
        // the choice, so it follows the modifier seeds.
        std::uint64_t random = MixBits(drawCount_ ^ drawOffset_);
        for (const MutationAnchor &anchor : anchors) {
            random = MixBits(random ^ static_cast<std::uint64_t>(
                                              anchor.timeMs) ^
                             (std::uint64_t{anchor.passIndex} << 32u) ^
                             (std::uint64_t{anchor.slot} << 48u));
        }
        if (settings_.varyBranchedSegmentCount && !escalating) {
            random = MixBits(random);
            if (settings_.geometricBranchedSegmentCount) {
                // Each extra segment halves the odds.
                std::size_t count = 1u;
                while (count < branchedCount && (random & 1u) != 0u) {
                    ++count;
                    random = MixBits(random);
                }
                branchedCount = count;
            } else {
                branchedCount = 1u + random % branchedCount;
            }
        }
        SelectBranchedSegments(branchedSegments, branchedCount,
                               MixBits(random));
        if (settings_.keepUnbranchedSegments) {
            for (std::size_t index = branchedCount;
                 index < branchedSegments.size(); ++index) {
                allocations_[branchedSegments[index]].clear();
            }
        }
        branchedSegments.resize(branchedCount);
        std::sort(branchedSegments.begin(), branchedSegments.end());
    }
    branchedThisTree_ = branchedSegments;
    const std::vector<std::uint64_t> activeBranchCounts =
            TreeBranchCounts(branchedSegments.size(), targetLeafCount_);
    branchCounts_.assign(segments_.size(), 1u);
    for (std::size_t index = 0u; index < branchedSegments.size(); ++index) {
        branchCounts_[branchedSegments[index]] = activeBranchCounts[index];
    }

    Branch root;
    root.session = context_.evaluator.CreateSession();
    root.state = Require(sandbox_.RestoreState(*branchState_),
                         "restoring tree root");
    root.inputs = treeBaseInputs_;
    if (!SameInputs(treeBaseInputs_, originalBaselineInputs_)) {
        Require(sandbox_.ReplaceInputs(treeBaseInputs_),
                "applying promoted tree baseline");
        root.inputs = Require(sandbox_.ReadInputs(),
                              "reading promoted tree baseline");
    }
    SimulatePrefix(root, segments_.front().minimumTimeMs - tick_);
    Expand(0u, root);
    return true;
}

template<bool Windowed>
SearchResult TreeSearchRun<Windowed>::Execute() {
    const SearchRunControl *control = context_.control;
    earliestMutationTimeMs_ = std::min<std::int64_t>(
            context_.mutator.EarliestMutationTimeMs(),
            context_.simulationHorizonMs);
    if (earliestMutationTimeMs_ < static_cast<std::int64_t>(tick_) ||
        earliestMutationTimeMs_ % tick_ != 0) {
        throw std::invalid_argument(
                "modifier pipeline must begin on or after the first whole "
                "tick");
    }
    CheckCancellation(control);
    recordsContactChecks_ = context_.evaluator.ReadsContactChecks();
    readsClock_ = context_.evaluator.UsesSearchClock() ||
            (context_.condition != nullptr && context_.condition->UsesSearchClock()) ||
            (Windowed && control != nullptr && (control->recordWindowClock || control->verifyWindowClock));
    PhysicsSandboxStateView current = Require(
            sandbox_.ReadState(), "reading initial sandbox state");
    plan_ = context_.evaluator.Plan(
            context_.simulationHorizonMs, earliestMutationTimeMs_, tick_);
    if (control != nullptr && control->evaluationEndTimeLimitMs) {
        plan_.endTimeMs = std::min(plan_.endTimeMs,
                                   *control->evaluationEndTimeLimitMs);
    }
    if (plan_.startTimeMs < tick_ ||
        plan_.endTimeMs < plan_.startTimeMs ||
        plan_.endTimeMs > context_.simulationHorizonMs ||
        plan_.startTimeMs % tick_ != 0 ||
        plan_.endTimeMs % tick_ != 0) {
        throw std::invalid_argument(
                "evaluation target returned an invalid observation plan: "
                "mutation=" +
                std::to_string(earliestMutationTimeMs_) +
                " start=" + std::to_string(plan_.startTimeMs) +
                " end=" + std::to_string(plan_.endTimeMs) +
                " Simulation horizon=" +
                std::to_string(context_.simulationHorizonMs));
    }
    if constexpr (Windowed) {
        observationStartMs_ = std::min(context_.condition->FirstTemporalScoringTickMs(plan_.startTimeMs, tick_),
                                      context_.condition->FirstWindowTickMs(tick_));
        conditionEndMs_ = std::min<std::int64_t>(
                context_.condition->WindowsEndMs(), context_.simulationHorizonMs);
        conditionEndMs_ -= conditionEndMs_ % tick_;
    }
    lastPatchTimeMs_ = std::min<std::int64_t>(
            context_.mutator.AffectedTimeRange().maximumTimeMs,
            context_.simulationHorizonMs);
    segments_ = TreeSegmentRanges(
            earliestMutationTimeMs_,
            std::min(lastPatchTimeMs_, ExecutionEnd()),
            settings_.segmentCount,
            tick_);
    if (segments_.empty()) {
        throw std::invalid_argument(
                "tree search needs mutable inputs inside the evaluation "
                "window; the window ends before the first mutable input");
    }
    targetLeafCount_ = settings_.leafCount != 0u
            ? settings_.leafCount
            : std::uint64_t{1} << settings_.segmentCount;

    const std::int64_t branchTimeMs =
            std::min(earliestMutationTimeMs_, ObservationStart()) - tick_;
    current = AdvanceTo(sandbox_, current.timeMs, branchTimeMs, tick_,
                        control);
    if (current.raceGivenUp) {
        throw std::invalid_argument("a script of the map ends the base run before the passes change anything (by " +
                                    std::to_string(branchTimeMs) + " ms): no attempt can score");
    }
    originalBaselineInputs_ = Require(sandbox_.ReadInputs(),
                                      "reading baseline inputs");
    branchState_ = Require(sandbox_.CaptureState(), "capturing branch state");
    branchView_ = current;
    mayRepeat_ = !Windowed && !readsClock_ && !context_.evaluator.UsesAttemptNumber() &&
            !(context_.condition != nullptr && context_.condition->UsesAttemptNumber());
    const bool mayRunTogether = !readsClock_ &&
            sandbox_.Backend() == forevervalidator::SimulationBackend::OptimizedCpu &&
            (context_.condition == nullptr || context_.condition->ReadsDriveOnly()) &&
            (control == nullptr || !control->attemptCompleted || control->mayBecomeBest);
    mayOnlyDrive_ = mayRunTogether && context_.evaluator.ReadsDriveOnly();
    drivenTicks_.KeepCarCondition(context_.evaluator.ReadsCarCondition() ||
                                  (context_.condition != nullptr && context_.condition->ReadsCarCondition()));
    drivenTicks_.KeepWheelShapes(context_.evaluator.ReadsWheelShapes() ||
                                 (context_.condition != nullptr && context_.condition->ReadsWheelShapes()));
    mayPassTogether_ = mayRunTogether && !Windowed && recordsContactChecks_ &&
            context_.evaluator.PassesOnDriveOnly() && !context_.evaluator.CompareAtEndOnly();
    // Same rule as BasicBruteForceSearch: without keyboard steering or stunt
    // scoring, analog insertion timestamps are unobservable.
    pruneRedundantAnalogInsertions_ = !current.stuntsScore &&
            std::none_of(originalBaselineInputs_.begin(),
                         originalBaselineInputs_.end(),
                         [](const PhysicsSandboxInputEvent &event) {
                             return event.action ==
                                            PhysicsSandboxInputAction::
                                                    SteerLeft ||
                                     event.action ==
                                             PhysicsSandboxInputAction::
                                                     SteerRight;
                         });

    ReportProgress(control, SearchProgressStage::Baseline, 0u);
    {
        if (control && control->recordWindowClock) activeClock_=std::make_shared<WindowClockEvidence>();
        Branch baseline;
        baseline.session = context_.evaluator.CreateSession();
        baseline.state = branchView_;
        baseline.inputs = originalBaselineInputs_;
        treeBaseInputs_ = originalBaselineInputs_;
        if constexpr (Windowed) {
            if (!attemptLocalWindows_) {
                // A fixed physical rule cannot be repaired before the first
                // edit. An attempt-local rule can differ even on that prefix.
                Simulate(baseline, earliestMutationTimeMs_ - tick_);
                bool failed = baseline.windows.failed;
                const auto now = static_cast<std::int64_t>(baseline.state.timeMs);
                const auto &windows = context_.condition->cuda.windows;
                for (std::size_t i = 0; i < windows.size(); ++i) {
                    if (windows[i].once && windows[i].toMs <= now &&
                        (baseline.windows.met & (1u << i)) == 0u)
                        failed = true;
                }
                if (failed)
                    throw std::invalid_argument("the unchanged prefix already breaks an always/once condition");
            }
        }
        Simulate(baseline, ExecutionEnd());
        FinishAttempt(baseline);
    }
    ReportLive(true);
    ReportProgress(control, SearchProgressStage::Mutations, 0u);

    if (control != nullptr && control->iterationIndexStride == 0u) {
        throw std::invalid_argument(
                "iteration index stride must be greater than zero");
    }
    indexStride_ = control == nullptr ? 1u : control->iterationIndexStride;
    attemptIndex_ = control == nullptr ? 0u : control->iterationIndexOffset;
    drawOffset_ = attemptIndex_;
    source_ = SearchWinnerSource::Mutation;
    mutationBaselineInputs_ = originalBaselineInputs_;
    // Draws that change nothing the target sees make no attempt: when none
    // of many in a row does, the passes have nothing to change (random
    // steering with no steering in its window, for one).
    constexpr std::uint32_t kEmptyTreesBeforeRefusal = 1000u;
    std::uint32_t emptyTrees = 0u;
    if (collections_.On() && !IterationLimitReached(control, iterations_)) {
        if (auto base = NextBase()) mutationBaselineInputs_ = std::move(*base);
    }
    while (!StopRequested(control) &&
           !IterationLimitReached(control, iterations_)) {
        if (!WaitForCpuTurn(control)) break;
        BeginIteration(control);
        const std::vector<PhysicsSandboxInputEvent> previousBase =
                mutationBaselineInputs_;
        const bool attempted = RunTree();
        ReleaseAttempt();
        if (!attempted) {
            if (++emptyTrees >= kEmptyTreesBeforeRefusal) {
                throw std::invalid_argument(
                        "tree search has nothing to change: no pass changes the base "
                        "inputs inside the search window");
            }
            continue;
        }
        emptyTrees = 0u;
        RecordTreeOutcome(settings_.autoPromoteBest && !collections_.On()
                ? !SameInputs(previousBase, mutationBaselineInputs_)
                : improvedInTree_);
    }

    CheckCancellation(control);
    if (control != nullptr && control->collectedBase) control->collectedBase(kNoCollection, CollectedBest(best_));
    ReportLive(true);
    Record(true);
    if (!best_.evaluation || !best_.snapshot) {
        throw NoEligibleEvaluation(AttemptWindowCounts{iterations_, evaluatorCalls_, totalMutationCount_});
    }
    const PhysicsSandboxStateView restored = Require(
            sandbox_.RestoreState(*best_.snapshot),
            "restoring global best state");
    if (!SameState(restored, best_.view)) {
        throw std::runtime_error(
                "restored global best does not match its captured state");
    }
    const bool mutationWon = best_.source == SearchWinnerSource::Mutation;
    if (mutationWon != (mutationImprovementCount_ > 0u)) {
        throw std::runtime_error(
                "mutation winner and improvement count are inconsistent");
    }
    return SearchResult{
            best_.source,
            best_.iterationIndex,
            best_.mutationCount,
            best_.evaluation->score,
            best_.evaluation->timeMs,
            best_.evaluation->description,
            best_.view,
            std::move(best_.inputs),
            {},
            iterations_,
            evaluatorCalls_,
            mutationImprovementCount_,
            totalMutationCount_,
            std::chrono::steady_clock::now() - started_,
            lastImprovementElapsed_,
            *best_.snapshot,
            best_.evaluation->objectiveScores,
            best_.evaluation->metricValues,
            bestClock_};
}

}  // namespace

// The defaults are the local search that won the strategy experiments: one
// of four segments changes per attempt and the others keep the current best,
// while multi-threaded workers keep separate lineages for five seconds
// between adoptions of the shared best.
OptionSettings DefaultTreeSearchOptionSettings() {
    return {{"segmentCount", "4"},
            {"leafCount", "0"},
            {"branchedSegmentCount", "1"},
            {"varyBranchedSegmentCount", "false"},
            {"unbranchedSegments", "keep"},
            {"flatWorkerCount", "0"},
            {"autoPromoteBest", "false"},
            {"collectAttempts", "0"},
            {"branchedSegmentDistribution", "uniform"},
            {"itemKeepPercent", "100"},
            {"segmentChoice", "random"},
            {"migrationSeconds", "5"},
            {"repeatImprovedSegments", "0"}};
}

std::optional<TreeSearchSettings> ParseTreeSearchSettings(
        const OptionSettings &settings) {
    if (ValidateOptionSettingKeys(settings,
                                  DefaultTreeSearchOptionSettings())) {
        return std::nullopt;
    }
    return ParseTreeSettings(settings);
}

std::optional<std::string> ValidateTreeSearchOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto keyError = ValidateOptionSettingKeys(
                settings, DefaultTreeSearchOptionSettings())) {
        return keyError;
    }
    if (!ParseBoolean(settings.at("autoPromoteBest"))) {
        return kUnreadableSetting;
    }
    if (!ParseCollectAttempts(settings)) return CollectAttemptsError();
    const auto segmentCount =
            ParseUnsignedDecimal32(settings.at("segmentCount"));
    if (!segmentCount || *segmentCount < kMinimumTreeSegmentCount ||
        *segmentCount > kMaximumTreeSegmentCount) {
        return "\"Segments\" must be a whole number from " +
                std::to_string(kMinimumTreeSegmentCount) + " to " +
                std::to_string(kMaximumTreeSegmentCount);
    }
    const auto leafCount = ParseUnsignedDecimal32(settings.at("leafCount"));
    if (!leafCount || *leafCount > kMaximumTreeLeafCount) {
        return "\"Leaves per tree\" must be 0 (automatic) or a whole number up "
               "to " + std::to_string(kMaximumTreeLeafCount);
    }
    const auto branchedSegmentCount =
            ParseUnsignedDecimal32(settings.at("branchedSegmentCount"));
    if (!branchedSegmentCount || *branchedSegmentCount > *segmentCount) {
        return "\"Segments changed per attempt\" must be 0 (all) or at most "
               "\"Segments\"";
    }
    if (!ParseBoolean(settings.at("varyBranchedSegmentCount"))) {
        return kUnreadableSetting;
    }
    const std::string &unbranched = settings.at("unbranchedSegments");
    if (unbranched != "draw" && unbranched != "keep") {
        return kUnreadableSetting;
    }
    const auto flatWorkerCount =
            ParseUnsignedDecimal32(settings.at("flatWorkerCount"));
    if (!flatWorkerCount ||
        *flatWorkerCount > kMaximumTreeFlatWorkerCount) {
        return "\"Basic bruteforce workers\" must be a whole number up to " +
                std::to_string(kMaximumTreeFlatWorkerCount);
    }
    if (!ParseTreeSettings(settings)) {
        return kUnreadableSetting;
    }
    if (tickDurationMs == 0u) {
        return "the tick length is 0";
    }
    return std::nullopt;
}

std::unique_ptr<SearchAlgorithm> CreateTreeSearch(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto error =
                ValidateTreeSearchOptionSettings(settings, tickDurationMs)) {
        throw std::invalid_argument(*error);
    }
    return std::make_unique<TreeSearch>(*ParseTreeSettings(settings));
}

OptionSettings DefaultAdaptiveEscalationOptionSettings() {
    return {{"segmentCount", "8"},
            {"escalateAfterTrees", "8"},
            {"migrationSeconds", "0"},
            {"autoPromoteBest", "false"},
            {"collectAttempts", "0"}};
}

std::optional<TreeSearchSettings> ParseAdaptiveEscalationSettings(
        const OptionSettings &settings) {
    if (ValidateOptionSettingKeys(settings,
                                  DefaultAdaptiveEscalationOptionSettings())) {
        return std::nullopt;
    }
    const auto segmentCount =
            ParseUnsignedDecimal32(settings.at("segmentCount"));
    const auto escalateAfterTrees =
            ParseUnsignedDecimal32(settings.at("escalateAfterTrees"));
    const auto migrationSeconds =
            ParseUnsignedDecimal32(settings.at("migrationSeconds"));
    const auto autoPromoteBest = ParseBoolean(settings.at("autoPromoteBest"));
    const auto collectAttempts = ParseCollectAttempts(settings);
    if (!segmentCount || !escalateAfterTrees || !migrationSeconds ||
        !autoPromoteBest || !collectAttempts ||
        *segmentCount < kMinimumTreeSegmentCount ||
        *segmentCount > kMaximumTreeSegmentCount ||
        *escalateAfterTrees == 0u ||
        *escalateAfterTrees > kMaximumEscalateAfterTrees) {
        return std::nullopt;
    }
    // Every escalation level keeps the unchanged segments at the current
    // best, so the search widens from one segment to all of them.
    TreeSearchSettings parsed;
    parsed.segmentCount = *segmentCount;
    parsed.keepUnbranchedSegments = true;
    parsed.escalateAfterTrees = *escalateAfterTrees;
    parsed.migrationSeconds = *migrationSeconds;
    parsed.autoPromoteBest = *autoPromoteBest;
    parsed.collectAttempts = *collectAttempts;
    return parsed;
}

std::optional<std::string> ValidateAdaptiveEscalationOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto keyError = ValidateOptionSettingKeys(
                settings, DefaultAdaptiveEscalationOptionSettings())) {
        return keyError;
    }
    if (!ParseBoolean(settings.at("autoPromoteBest"))) {
        return kUnreadableSetting;
    }
    if (!ParseCollectAttempts(settings)) return CollectAttemptsError();
    const auto segmentCount =
            ParseUnsignedDecimal32(settings.at("segmentCount"));
    if (!segmentCount || *segmentCount < kMinimumTreeSegmentCount ||
        *segmentCount > kMaximumTreeSegmentCount) {
        return "\"Segments\" must be a whole number from " +
                std::to_string(kMinimumTreeSegmentCount) + " to " +
                std::to_string(kMaximumTreeSegmentCount);
    }
    const auto escalateAfterTrees =
            ParseUnsignedDecimal32(settings.at("escalateAfterTrees"));
    if (!escalateAfterTrees || *escalateAfterTrees == 0u ||
        *escalateAfterTrees > kMaximumEscalateAfterTrees) {
        return "\"Trees without improvement before widening\" must be a whole "
               "number from 1 to " + std::to_string(kMaximumEscalateAfterTrees);
    }
    if (!ParseUnsignedDecimal32(settings.at("migrationSeconds"))) {
        return kUnreadableSetting;
    }
    if (tickDurationMs == 0u) {
        return "the tick length is 0";
    }
    return std::nullopt;
}

std::unique_ptr<SearchAlgorithm> CreateAdaptiveEscalationSearch(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto error = ValidateAdaptiveEscalationOptionSettings(
                settings, tickDurationMs)) {
        throw std::invalid_argument(*error);
    }
    return std::make_unique<TreeSearch>(
            *ParseAdaptiveEscalationSettings(settings));
}

std::vector<MutationTimeRange> TreeSegmentRanges(
        std::int64_t firstInputTimeMs,
        std::int64_t lastInputTimeMs,
        std::uint32_t segmentCount,
        std::uint32_t tickDurationMs) {
    if (tickDurationMs == 0u || segmentCount == 0u ||
        lastInputTimeMs < firstInputTimeMs) {
        return {};
    }
    const std::int64_t tick = tickDurationMs;
    const std::int64_t windowTicks =
            (lastInputTimeMs - firstInputTimeMs) / tick + 1;
    const std::int64_t count =
            std::min<std::int64_t>(segmentCount, windowTicks);
    std::vector<MutationTimeRange> ranges;
    ranges.reserve(static_cast<std::size_t>(count));
    for (std::int64_t index = 0; index < count; ++index) {
        const std::int64_t begin =
                firstInputTimeMs + windowTicks * index / count * tick;
        const std::int64_t end =
                firstInputTimeMs + windowTicks * (index + 1) / count * tick;
        ranges.push_back({begin, end - tick});
    }
    return ranges;
}

std::vector<std::uint64_t> TreeBranchCounts(
        std::size_t activeSegmentCount,
        std::uint64_t targetLeafCount) {
    if (activeSegmentCount == 0u) {
        return {};
    }
    const auto power = [&](std::uint64_t base) {
        std::uint64_t product = 1u;
        for (std::size_t index = 0u; index < activeSegmentCount; ++index) {
            if (product > targetLeafCount / base) {
                return targetLeafCount + 1u;
            }
            product *= base;
        }
        return product;
    };
    std::uint64_t base = std::max<std::uint64_t>(
            1u,
            static_cast<std::uint64_t>(std::floor(std::pow(
                    static_cast<double>(targetLeafCount),
                    1.0 / static_cast<double>(activeSegmentCount)))));
    while (base > 1u && power(base) > targetLeafCount) --base;
    while (power(base + 1u) <= targetLeafCount) ++base;

    std::vector<std::uint64_t> counts(activeSegmentCount, base);
    std::uint64_t product = power(base);
    for (std::size_t index = activeSegmentCount; index-- > 0u;) {
        const std::uint64_t widened = product / base * (base + 1u);
        if (widened > targetLeafCount) break;
        counts[index] = base + 1u;
        product = widened;
    }
    return counts;
}

TreeSearch::TreeSearch(std::uint32_t segmentCount, bool autoPromoteBest)
    : settings_{segmentCount, 0u, 0u, false, false, 0u, autoPromoteBest} {}

TreeSearch::TreeSearch(TreeSearchSettings settings) : settings_(settings) {}

SearchResult TreeSearch::Run(const SearchExecutionContext &context) const {
    const auto started = std::chrono::steady_clock::now();
    if (context.tickDurationMs == 0u) {
        throw std::invalid_argument(
                "tick duration must be greater than zero");
    }
    // Conditions that read the last improvement's car: attempts are judged
    // and accepted one by one in the order of their numbers, the same on
    // every engine, so they are drawn by number instead of from trees
    // (segment_attempts.h).
    if (IsGpuSimulationBackend(CandidateBackend(context)) ||
        (context.condition && context.condition->UsesLastImprovementState())) {
        return BasicBruteForceSearch(settings_).Run(context);
    }
    if (context.condition && (context.condition->HasWindows() || context.condition->HasTemporalPredicates())) {
        TreeSearchRun<true> run(context, settings_, started);
        return run.Execute();
    }
    TreeSearchRun<false> run(context, settings_, started);
    return run.Execute();
}

}  // namespace forevertas
