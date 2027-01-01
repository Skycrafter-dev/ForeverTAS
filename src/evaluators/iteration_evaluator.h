#ifndef FOREVERTAS_EVALUATORS_ITERATION_EVALUATOR_H
#define FOREVERTAS_EVALUATORS_ITERATION_EVALUATOR_H

#include "evaluators/evaluation_description.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <forevervalidator/experimental/physics_sandbox.h>

namespace forevertas {

struct ConditionExecutionContext;

struct EvaluationPlan {
    std::int64_t startTimeMs = 0;
    std::int64_t endTimeMs = 0;
};

struct EvaluationSample {
    EvaluationSample() = default;
    EvaluationSample(double scoreValue, double timeValue,
                     EvaluationDescription descriptionValue,
                     std::vector<double> objectiveScoreValues = {},
                     std::vector<double> metricValueValues = {})
        : score(scoreValue), timeMs(timeValue),
          description(std::move(descriptionValue)),
          objectiveScores(std::move(objectiveScoreValues)),
          metricValues(std::move(metricValueValues)) {}

    double score = 0.0;
    double timeMs = 0.0;
    EvaluationDescription description;
    std::vector<double> objectiveScores;
    std::vector<double> metricValues;
};

class IterationEvaluationSession {
public:
    virtual ~IterationEvaluationSession() = default;
    virtual void SetExecutionContext(const ConditionExecutionContext &) {}
    // A native tick inside the score interval rejected by Conditions.
    // Stateful objectives may still need the tick without scoring it.
    virtual void ObserveRejectedTick(const forevervalidator::experimental::PhysicsSandboxStateView &,
                                     const forevervalidator::experimental::PhysicsSandboxStateView &) {}
    // True only after all samples relevant to this candidate have been consumed.
    virtual bool IsComplete() const { return false; }
    virtual std::optional<EvaluationSample> Observe(
            const std::optional<
                    forevervalidator::experimental::PhysicsSandboxStateView>
                    &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &current) = 0;
    // Quicker than Observe, for a tick that leaves nothing behind: true only
    // if it would give no sample, or a finite one that is strictly worse
    // than the incumbent. False says nothing.
    virtual bool IsWorse(const forevervalidator::experimental::PhysicsSandboxStateView &,
                         const EvaluationSample &) const {
        return false;
    }
    // How many of the ticks from first until last are worse like that, one
    // after the other, with the race not over in any of them. Fewer is fine.
    virtual std::size_t WorseTicks(const forevervalidator::experimental::PhysicsSandboxTicks &,
                                   std::size_t /*first*/, std::size_t /*last*/,
                                   const EvaluationSample &) const {
        return 0u;
    }
    // As Observe, but there may be no sample where it is worse than the
    // incumbent.
    virtual std::optional<EvaluationSample> ObserveForImprovement(
            const std::optional<
                    forevervalidator::experimental::PhysicsSandboxStateView>
                    &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &current,
            const EvaluationSample &incumbent) {
        return IsWorse(current, incumbent) ? std::nullopt : Observe(previous, current);
    }
    // Only whether the attempt is better than this counts, as one that seems so
    // runs again: what can only make it worse need not be worked out exactly.
    virtual void SeekBetterThan(const EvaluationSample &) {}
    // Targets compared at an attempt's end only (CompareAtEndOnly): Observe,
    // giving just the sample's time. Accumulated() is the last one in full.
    virtual std::optional<double> Accumulate(
            const std::optional<
                    forevervalidator::experimental::PhysicsSandboxStateView>
                    &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &current) {
        std::optional<EvaluationSample> sample = Observe(previous, current);
        if (!sample) return std::nullopt;
        const double timeMs = sample->timeMs;
        accumulated_ = std::move(sample);
        return timeMs;
    }
    virtual std::optional<EvaluationSample> Accumulated() const { return accumulated_; }
    // Where ReadsContactChecks: whether the tick after this state could give
    // a sample as good as the incumbent. If not, a search that wants only
    // improvements lets it pass without its contact checks.
    virtual bool MayImproveNext(
            const forevervalidator::experimental::PhysicsSandboxStateView &,
            const EvaluationSample &) const {
        return true;
    }
    // After such a tick: whether it was not what MayImproveNext went by, so
    // that it has to be observed after all.
    virtual bool MissedImprovement(
            const forevervalidator::experimental::PhysicsSandboxStateView &,
            const forevervalidator::experimental::PhysicsSandboxStateView &,
            const EvaluationSample &) const {
        return true;
    }
    // About how many ticks from this state on give no sample as good as the
    // incumbent: those run back to back, and the two above tell of each one
    // afterwards.
    virtual std::size_t TicksWithoutImprovement(
            const forevervalidator::experimental::PhysicsSandboxStateView &,
            const EvaluationSample &) const {
        return 0u;
    }
    // Whether what a tick gives depends on the ticks before it, so that those
    // that passed are missed. After KeepMemory, ObserveForImprovement is then
    // given them again: all of them (RecallMemory), or just the last few
    // (ForgetMemory) if it is sure of the tick wanted all the same.
    virtual bool MissesTicks() const { return false; }
    virtual void KeepMemory() {}
    virtual void RecallMemory() {}
    virtual void ForgetMemory() {}
    virtual bool IsUnsure() const { return false; }   // of the last tick
    // It was sure of that, but may not be of the next: if it is unsure of one
    // later on, it has to be given them again until then.
    virtual bool IsMemoryUnknown() const { return false; }
    // Tree search continues several branches from one observed prefix, so
    // every session must copy its complete timeline state.
    virtual std::unique_ptr<IterationEvaluationSession> Clone() const = 0;

private:
    std::optional<EvaluationSample> accumulated_;
};

class IterationEvaluator {
public:
    virtual ~IterationEvaluator() = default;
    // Targets that need the loaded map (its triggers, the car's shape)
    // read it here, once, before any session.
    virtual void BindScene(
            const forevervalidator::experimental::PhysicsSandbox &) {}
    // After BindScene: what the GPU form of the target needs from the scene
    // that its settings alone do not give (the Distance target's tables
    // around walls).
    virtual void CompleteGpuEvaluator(
            forevervalidator::experimental::PhysicsSandboxCudaEvaluator &) const {}
    virtual EvaluationPlan Plan(std::int64_t simulationHorizonMs,
                                std::int64_t earliestMutationTimeMs,
                                std::uint32_t tickDurationMs) const = 0;
    virtual std::unique_ptr<IterationEvaluationSession> CreateSession()
            const = 0;
    virtual bool IsBetter(const EvaluationSample &iteration,
                          const EvaluationSample &incumbent) const = 0;
    virtual bool IsEquivalent(const EvaluationSample &iteration,
                              const EvaluationSample &incumbent) const {
        return iteration.score == incumbent.score;
    }
    virtual bool CompareAtEndOnly() const { return false; }
    // Whether a session reads PhysicsSandboxStateView::contactChecks, which
    // make a tick slower to simulate.
    virtual bool ReadsContactChecks() const { return false; }
    // Whether a session reads nothing of a state but what
    // PhysicsSandboxTicks::Read puts there: such ticks can run back to back.
    virtual bool ReadsDriveOnly() const { return false; }
    // Whether some of that is there only after KeepCarCondition.
    virtual bool ReadsCarCondition() const { return false; }
    // The same after KeepWheelShapes.
    virtual bool ReadsWheelShapes() const { return false; }
    // Whether TicksWithoutImprovement, MayImproveNext, MissedImprovement and
    // ObserveRejectedTick read no more than that.
    virtual bool PassesOnDriveOnly() const { return false; }
    // Where ReadsContactChecks: whether ObserveForImprovement reads no more
    // than PhysicsSandboxTicks::Read gives against such an incumbent.
    virtual bool ReadsDriveOnlyAgainst(const EvaluationSample &) const { return false; }
    // Where ReadsDriveOnly: a session, against such an incumbent, need not be
    // told of a PhysicsSandboxStateView::finishTime later than this. 0: it
    // never reads one.
    virtual std::uint64_t LatestFinishTimeNs(const EvaluationSample &) const { return 0u; }
    // Whether a session reads the clocks of SetExecutionContext.
    virtual bool UsesSearchClock() const { return false; }
    // Whether it reads which attempt it is there.
    virtual bool UsesAttemptNumber() const { return false; }
    // Targets whose samples only get worse with time (finish and entry
    // times) return the latest sample time that could still beat the
    // incumbent, letting searches stop hopeless attempts early.
    virtual std::optional<double> LatestImprovingTimeMs(
            const EvaluationSample &) const {
        return std::nullopt;
    }
};

inline bool ImprovesSearchResult(
        const IterationEvaluator &evaluator,
        const EvaluationSample &candidate,
        std::size_t candidateInputCount,
        const EvaluationSample &incumbent,
        std::size_t incumbentInputCount) {
    if (evaluator.IsBetter(candidate, incumbent)) {
        return true;
    }
    // EvaluationSample::score is the evaluator ordering key. Once the
    // candidate is not strictly better, a different score is strictly worse;
    // only an equal score is eligible for the input-count tie break.
    if (!evaluator.IsEquivalent(candidate, incumbent)) {
        return false;
    }
    return candidateInputCount < incumbentInputCount;
}

}  // namespace forevertas

#endif
