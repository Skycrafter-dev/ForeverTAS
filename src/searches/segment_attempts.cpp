#include "searches/segment_attempts.h"

#include "mutations/input_event_utils.h"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace forevertas {
namespace {

using forevervalidator::experimental::PhysicsSandboxInputValueKind;
using forevervalidator::experimental::PhysicsSandboxSwitchState;

// The segments an attempt changes: `changed` of `count`, each set as likely
// as any other (selection sampling over a splitmix64 sequence).
std::vector<bool> SelectSegments(std::uint64_t seed, std::uint32_t count, std::uint32_t changed) {
    std::vector<bool> selected(count, false);
    std::uint64_t state = seed;
    for (std::uint32_t index = 0u; index < count; ++index) {
        state += UINT64_C(0x9e3779b97f4a7c15);
        std::uint64_t value = state;
        value = (value ^ (value >> 30u)) * UINT64_C(0xbf58476d1ce4e5b9);
        value = (value ^ (value >> 27u)) * UINT64_C(0x94d049bb133111eb);
        value ^= value >> 31u;
        if (value % (count - index) < changed) {
            selected[index] = true;
            --changed;
        }
    }
    return selected;
}

std::int32_t EventValue(const SandboxInputEvent &event) {
    return event.value.kind == PhysicsSandboxInputValueKind::Analog
            ? static_cast<std::int32_t>(event.value.analog)
            : static_cast<std::int32_t>(event.value.switchState);
}

bool Pressed(const SandboxInputEvent &event) {
    return event.value.kind == PhysicsSandboxInputValueKind::Switch &&
            event.value.switchState != PhysicsSandboxSwitchState::Released;
}

struct HeldInputs {
    bool accelerate = false, brake = false, steerLeft = false, steerRight = false;
    std::int32_t accelerateTime = 0, brakeTime = 0, gasTime = 0;
    std::int32_t steerLeftTime = 0, steerRightTime = 0, steerTime = 0;
    std::int32_t gas = 0, steer = 0;

    void Apply(const SandboxInputEvent &event) {
        switch (event.action) {
        case SandboxInputAction::Accelerate:
            accelerate = Pressed(event);
            accelerateTime = event.timeMs;
            break;
        case SandboxInputAction::Gas:
            gas = EventValue(event);
            gasTime = event.timeMs;
            break;
        case SandboxInputAction::Brake:
            brake = Pressed(event);
            brakeTime = event.timeMs;
            break;
        case SandboxInputAction::Steer:
            steer = EventValue(event);
            steerTime = event.timeMs;
            break;
        case SandboxInputAction::SteerLeft:
            steerLeft = Pressed(event);
            steerLeftTime = event.timeMs;
            break;
        case SandboxInputAction::SteerRight:
            steerRight = Pressed(event);
            steerRightTime = event.timeMs;
            break;
        default:
            break;
        }
    }
    bool AnalogSteeringWins() const {
        const std::int32_t digital = std::max(steerLeftTime, steerRightTime);
        return steerTime > digital ||
                (steerTime == digital && !steerLeft && !steerRight && (steer > 655 || steer < -655));
    }
    bool AnalogGasWins() const {
        const std::int32_t digital = std::max(accelerateTime, brakeTime);
        return gasTime > digital || (gasTime == digital && !accelerate && !brake);
    }
};

SandboxInputEvent Switch(std::int64_t timeMs, SandboxInputAction action, bool pressed) {
    SandboxInputEvent event;
    event.timeMs = static_cast<std::int32_t>(timeMs);
    event.action = action;
    event.value.kind = PhysicsSandboxInputValueKind::Switch;
    event.value.switchState = pressed ? PhysicsSandboxSwitchState::Pressed : PhysicsSandboxSwitchState::Released;
    return event;
}

SandboxInputEvent Analog(std::int64_t timeMs, SandboxInputAction action, std::int32_t value) {
    SandboxInputEvent event;
    event.timeMs = static_cast<std::int32_t>(timeMs);
    event.action = action;
    event.value.kind = PhysicsSandboxInputValueKind::Analog;
    event.value.analog = SaturateAnalogInputState(value);
    return event;
}

// After a changed segment the car's controls go back to what the inputs the
// attempt started from hold there (FV: RestoreSegmentControls). Steering and
// mixed analog and keyboard pedals need two moments inside the next tick, to
// decide which of the two counts; keyboard pedals alone go back on the tick.
void RestoreControls(const std::vector<SandboxInputEvent> &baseline,
                     std::vector<SandboxInputEvent> &events,
                     std::int64_t mutableFromTimeMs,
                     std::int64_t segmentEndMs,
                     std::uint32_t tickDurationMs) {
    const std::int64_t priorityEnd = segmentEndMs + 2;
    const std::int64_t nextTick = segmentEndMs + tickDurationMs;
    struct Followed {
        HeldInputs held;
        std::optional<bool> accelerate, brake;  // pressed or released up to the next tick
        bool analogGas = false;
    };
    const auto follow = [&](const std::vector<SandboxInputEvent> &inputs) {
        Followed followed;
        for (const SandboxInputEvent &event : inputs) {
            if (event.timeMs < mutableFromTimeMs) {
                followed.held.Apply(event);
                followed.analogGas = followed.held.gasTime != 0 || followed.held.gas != 0;
                continue;
            }
            followed.analogGas |= event.action == SandboxInputAction::Gas;
            if (event.timeMs <= priorityEnd) {
                followed.held.Apply(event);
            } else if (event.timeMs <= nextTick) {
                if (event.action == SandboxInputAction::Accelerate) followed.accelerate = Pressed(event);
                else if (event.action == SandboxInputAction::Brake) followed.brake = Pressed(event);
            }
        }
        return followed;
    };
    const Followed before = follow(baseline);
    const Followed after = follow(events);
    const HeldInputs &expected = before.held;
    const HeldInputs &actual = after.held;
    if (expected.steer != actual.steer || expected.steerLeft != actual.steerLeft ||
        expected.steerRight != actual.steerRight ||
        expected.AnalogSteeringWins() != actual.AnalogSteeringWins()) {
        const bool analogLast = expected.AnalogSteeringWins();
        const std::int64_t analogTime = segmentEndMs + (analogLast ? 2 : 1);
        const std::int64_t digitalTime = segmentEndMs + (analogLast ? 1 : 2);
        events.push_back(Analog(analogTime, SandboxInputAction::Steer, expected.steer));
        events.push_back(Switch(digitalTime, SandboxInputAction::SteerLeft, expected.steerLeft));
        events.push_back(Switch(digitalTime, SandboxInputAction::SteerRight, expected.steerRight));
    }
    if (before.analogGas) {
        if (expected.accelerate != actual.accelerate || expected.brake != actual.brake ||
            expected.gas != actual.gas || expected.AnalogGasWins() != actual.AnalogGasWins()) {
            const bool analogLast = expected.AnalogGasWins();
            const std::int64_t analogTime = segmentEndMs + (analogLast ? 2 : 1);
            const std::int64_t digitalTime = segmentEndMs + (analogLast ? 1 : 2);
            events.push_back(Analog(analogTime, SandboxInputAction::Gas, expected.gas));
            events.push_back(Switch(digitalTime, SandboxInputAction::Accelerate, expected.accelerate));
            events.push_back(Switch(digitalTime, SandboxInputAction::Brake, expected.brake));
        }
        return;
    }
    const bool accelerate = before.accelerate.value_or(expected.accelerate);
    const bool brake = before.brake.value_or(expected.brake);
    if (accelerate != after.accelerate.value_or(actual.accelerate))
        events.push_back(Switch(nextTick, SandboxInputAction::Accelerate, accelerate));
    if (brake != after.brake.value_or(actual.brake))
        events.push_back(Switch(nextTick, SandboxInputAction::Brake, brake));
}

}  // namespace

SegmentSchedule::SegmentSchedule(std::uint32_t segmentCount, const TreeSearchSettings &settings)
    : segmentCount_(std::max(segmentCount, 1u)) {
    if (settings.escalateAfterTrees != 0u) {
        // one tree is 2^segments attempts, unless the setup gives its size
        const std::uint64_t tree = settings.leafCount != 0u
                ? settings.leafCount
                : std::uint64_t{1u} << std::min(segmentCount_, kMaximumTreeSegmentCount);
        attemptsPerCount_ = tree * settings.escalateAfterTrees;
    } else {
        changedCount_ = settings.branchedSegmentCount == 0u
                ? segmentCount_ : std::min(segmentCount_, settings.branchedSegmentCount);
    }
}

std::uint32_t SegmentSchedule::ChangedSegments(std::uint64_t attemptsSinceImprovement) const {
    if (attemptsPerCount_ == 0u) return changedCount_;
    const std::uint64_t doublings = attemptsSinceImprovement / attemptsPerCount_;
    return doublings >= 32u ? segmentCount_ : static_cast<std::uint32_t>(
            std::min<std::uint64_t>(segmentCount_, std::uint64_t{1u} << doublings));
}

std::uint64_t SegmentSchedule::AttemptsAtThisCount(std::uint64_t attemptsSinceImprovement) const {
    if (attemptsPerCount_ == 0u || ChangedSegments(attemptsSinceImprovement) == segmentCount_)
        return std::numeric_limits<std::uint64_t>::max();
    return attemptsPerCount_ - attemptsSinceImprovement % attemptsPerCount_;
}

std::uint64_t AttemptsSinceImprovement(std::uint64_t attempt, std::optional<std::uint64_t> improvedAt,
                                       std::uint64_t firstAttempt) {
    const std::uint64_t from = improvedAt ? *improvedAt + 1u : firstAttempt;
    return attempt >= from ? attempt - from : 0u;
}

SegmentAttempts::SegmentAttempts(const InputMutator &mutator, std::vector<MutationTimeRange> segments,
                                 std::uint32_t tickDurationMs, std::int64_t mutableFromTimeMs)
    : segments_(std::move(segments)), tickDurationMs_(tickDurationMs), mutableFromTimeMs_(mutableFromTimeMs) {
    const std::vector<const InputMutator *> passes = mutator.Passes();
    if (segments_.empty() || passes.empty())
        throw std::invalid_argument("The search has no segment its passes can change.");
    selectionSeed_ = static_cast<std::uint64_t>(passes.front()->RandomSeed()) << 32u;
    passes_.resize(segments_.size());
    for (std::size_t segment = 0u; segment < segments_.size(); ++segment) {
        for (const InputMutator *pass : passes)
            passes_[segment].push_back(pass->WithinTimes(segments_[segment]));
    }
}

MutationResult SegmentAttempts::Draw(const std::vector<SandboxInputEvent> &baseline, std::uint64_t attempt,
                                     std::uint32_t changedSegments, bool pruneRedundantAnalogInsertions) const {
    const std::uint32_t segmentCount = static_cast<std::uint32_t>(segments_.size());
    const std::vector<bool> selected =
            SelectSegments(attempt ^ selectionSeed_, segmentCount, changedSegments);
    std::vector<SandboxInputEvent> events = baseline;
    for (std::uint32_t segment = 0u; segment < segmentCount; ++segment) {
        if (!selected[segment]) continue;
        const auto &passes = passes_[segment];
        for (std::size_t pass = 0u; pass < passes.size(); ++pass) {
            if (!passes[pass]) continue;
            MutationRequest request{events, attempt, static_cast<std::uint32_t>(pass + segment * passes.size()),
                                    tickDurationMs_, mutableFromTimeMs_};
            request.pruneRedundantAnalogInsertions = pruneRedundantAnalogInsertions;
            request.keepInputTimes = true;
            events = passes[pass]->Mutate(request).inputs;
        }
        // (into the next segment when that one changes too: it puts them back)
        const std::int64_t end = segments_[segment].maximumTimeMs;
        const bool nextChanges = segment + 1u < segmentCount && selected[segment + 1u] &&
                segments_[segment + 1u].minimumTimeMs <= end + tickDurationMs_;
        if (!nextChanges) RestoreControls(baseline, events, mutableFromTimeMs_, end, tickDurationMs_);
        NormalizeMutableInputEvents(events, baseline, 0u, mutableFromTimeMs_);
    }
    const std::size_t changes = EffectiveInputChangeCount(baseline, events);
    return {std::move(events), changes};
}

}  // namespace forevertas
