#include "mutations/input_event_utils.h"

#include "mutations/input_mutator.h"

#include <algorithm>
#include <array>
#include <iterator>
#include <limits>
#include <utility>

namespace forevertas {
namespace {

using forevervalidator::experimental::PhysicsSandboxInputValueKind;
using forevervalidator::experimental::PhysicsSandboxSwitchState;

constexpr AnalogInputState kEngineAnalogSteeringDeadZone = 655;

bool SameValue(const SandboxInputEvent &left,
               const SandboxInputEvent &right) {
    if (left.value.kind != right.value.kind) return false;
    switch (left.value.kind) {
    case PhysicsSandboxInputValueKind::None:
        return true;
    case PhysicsSandboxInputValueKind::Switch:
        return left.value.switchState == right.value.switchState;
    case PhysicsSandboxInputValueKind::Analog:
        return left.value.analog == right.value.analog;
    }
    return false;
}

}  // namespace

std::int64_t AlignInputTime(std::int64_t timeMs,
                            std::uint32_t tickDurationMs) {
    if (tickDurationMs == 0u) return timeMs;
    const std::int64_t tick = static_cast<std::int64_t>(tickDurationMs);
    if (timeMs <= 0) return 0;
    return (timeMs / tick) * tick;
}

AnalogInputState SaturateAnalogInputState(std::int64_t value) {
    return static_cast<AnalogInputState>(std::clamp<std::int64_t>(
            value, kAnalogInputMinimum, kAnalogInputMaximum));
}

bool SameInputEvent(const SandboxInputEvent &left,
                    const SandboxInputEvent &right) {
    return left.timeMs == right.timeMs && left.action == right.action &&
           SameValue(left, right);
}

std::vector<SandboxInputEvent> MergeInputEvents(
        std::vector<SandboxInputEvent> fixed,
        std::vector<SandboxInputEvent> others) {
    // An event of `others` already among the fixed ones is kept once (each
    // fixed event stands for one); the others' own repeats stay, as a press,
    // release and press again in one tick. Equal events share a time: only
    // those of one time are compared.
    const auto byTime = [](const SandboxInputEvent &left,
                           const SandboxInputEvent &right) {
        return left.timeMs < right.timeMs;
    };
    std::stable_sort(fixed.begin(), fixed.end(), byTime);
    std::stable_sort(others.begin(), others.end(), byTime);
    std::vector<SandboxInputEvent> result;
    result.reserve(fixed.size() + others.size());
    std::vector<bool> matched;
    auto nextFixed = fixed.cbegin();
    auto nextOther = others.cbegin();
    while (nextFixed != fixed.cend() || nextOther != others.cend()) {
        const std::int32_t time =
                nextOther == others.cend() ||
                                (nextFixed != fixed.cend() &&
                                 nextFixed->timeMs <= nextOther->timeMs)
                        ? nextFixed->timeMs
                        : nextOther->timeMs;
        const std::size_t sameTime = result.size();
        for (; nextFixed != fixed.cend() && nextFixed->timeMs == time;
             ++nextFixed) {
            result.push_back(*nextFixed);
        }
        const std::size_t fixedCount = result.size() - sameTime;
        matched.assign(fixedCount, false);
        for (; nextOther != others.cend() && nextOther->timeMs == time;
             ++nextOther) {
            const SandboxInputEvent &event = *nextOther;
            std::size_t index = 0u;
            while (index < fixedCount &&
                   (matched[index] ||
                    !SameInputEvent(result[sameTime + index], event))) {
                ++index;
            }
            if (index < fixedCount) {
                matched[index] = true;
            } else {
                result.push_back(event);
            }
        }
    }
    return result;
}

void NormalizeInputEvents(std::vector<SandboxInputEvent> &events,
                          std::uint32_t tickDurationMs) {
    for (SandboxInputEvent &event : events) {
        event.timeMs = AlignInputTime(event.timeMs, tickDurationMs);
        if (event.value.kind == PhysicsSandboxInputValueKind::Analog) {
            event.value.analog =
                    SaturateAnalogInputState(event.value.analog);
        } else if (event.value.kind == PhysicsSandboxInputValueKind::Switch) {
            event.value.switchState =
                    event.value.switchState !=
                                    PhysicsSandboxSwitchState::Released
                    ? PhysicsSandboxSwitchState::Pressed
                    : PhysicsSandboxSwitchState::Released;
        }
    }

    std::stable_sort(events.begin(), events.end(),
                     [](const SandboxInputEvent &left,
                        const SandboxInputEvent &right) {
                         return left.timeMs < right.timeMs;
                     });

    std::vector<SandboxInputEvent> normalized;
    normalized.reserve(events.size());
    std::size_t groupStart = 0u;
    for (const SandboxInputEvent &event : events) {
        if (normalized.empty() || normalized.back().timeMs != event.timeMs) {
            groupStart = normalized.size();
        }
        auto duplicate = std::find_if(
                normalized.begin() + groupStart, normalized.end(),
                [&event](const SandboxInputEvent &existing) {
                    return existing.timeMs == event.timeMs &&
                           existing.action == event.action;
                });
        if (duplicate != normalized.end()) {
            *duplicate = event;
        } else {
            normalized.push_back(event);
        }
    }
    events.swap(normalized);
}

void ConvertKeyboardSteeringToAnalog(
        std::vector<SandboxInputEvent> &events) {
    struct SteeringState {
        bool left = false;
        bool right = false;
        std::int32_t leftTimeMs = 0;
        std::int32_t rightTimeMs = 0;
        std::int32_t analogTimeMs = 0;
        AnalogInputState analog = 0;
    } state;

    std::stable_sort(events.begin(), events.end(),
                     [](const SandboxInputEvent &left,
                        const SandboxInputEvent &right) {
                         return left.timeMs < right.timeMs;
                     });

    std::vector<SandboxInputEvent> converted;
    converted.reserve(events.size());
    std::size_t first = 0u;
    while (first < events.size()) {
        std::size_t last = first + 1u;
        while (last < events.size() &&
               events[last].timeMs == events[first].timeMs) {
            ++last;
        }

        bool steeringChanged = false;
        for (std::size_t index = first; index < last; ++index) {
            const SandboxInputEvent &event = events[index];
            if (event.action == SandboxInputAction::Steer &&
                event.value.kind ==
                        PhysicsSandboxInputValueKind::Analog &&
                forevervalidator::IsAnalogInputStateValid(
                        event.value.analog)) {
                state.analog = event.value.analog;
                state.analogTimeMs = event.timeMs;
                steeringChanged = true;
            } else if (
                    event.action == SandboxInputAction::SteerLeft &&
                    event.value.kind ==
                            PhysicsSandboxInputValueKind::Switch) {
                state.left = event.value.switchState !=
                        PhysicsSandboxSwitchState::Released;
                state.leftTimeMs = event.timeMs;
                steeringChanged = true;
            } else if (
                    event.action == SandboxInputAction::SteerRight &&
                    event.value.kind ==
                            PhysicsSandboxInputValueKind::Switch) {
                state.right = event.value.switchState !=
                        PhysicsSandboxSwitchState::Released;
                state.rightTimeMs = event.timeMs;
                steeringChanged = true;
            } else {
                converted.push_back(event);
            }
        }

        if (steeringChanged) {
            const std::int32_t digitalTimeMs =
                    std::max(state.leftTimeMs, state.rightTimeMs);
            const std::int64_t analogMagnitude =
                    state.analog < 0
                    ? -static_cast<std::int64_t>(state.analog)
                    : static_cast<std::int64_t>(state.analog);
            const bool analogWins =
                    state.analogTimeMs > digitalTimeMs ||
                    (state.analogTimeMs == digitalTimeMs &&
                     !state.left && !state.right &&
                     analogMagnitude >
                             kEngineAnalogSteeringDeadZone);
            const AnalogInputState effective = analogWins
                    ? state.analog
                    : state.left
                    ? kAnalogInputMinimum
                    : state.right
                    ? kAnalogInputMaximum
                    : 0;
            SandboxInputEvent analog;
            analog.timeMs = events[first].timeMs;
            analog.action = SandboxInputAction::Steer;
            analog.value.kind = PhysicsSandboxInputValueKind::Analog;
            analog.value.analog = effective;
            converted.push_back(analog);
        }
        first = last;
    }
    events.swap(converted);
}

std::vector<SandboxInputEvent> MutableInputEvents(
        const std::vector<SandboxInputEvent> &events,
        std::int64_t mutableFromTimeMs) {
    std::vector<SandboxInputEvent> mutableEvents;
    mutableEvents.reserve(events.size());
    for (const SandboxInputEvent &event : events) {
        if (event.timeMs >= mutableFromTimeMs) mutableEvents.push_back(event);
    }
    return mutableEvents;
}

void NormalizeMutableInputEvents(
        std::vector<SandboxInputEvent> &events,
        const std::vector<SandboxInputEvent> &baseline,
        std::uint32_t tickDurationMs,
        std::int64_t mutableFromTimeMs) {
    std::vector<SandboxInputEvent> mutableEvents =
            MutableInputEvents(events, mutableFromTimeMs);
    NormalizeInputEvents(mutableEvents, tickDurationMs);

    std::vector<SandboxInputEvent> combined;
    combined.reserve(baseline.size() + mutableEvents.size());
    for (const SandboxInputEvent &event : baseline) {
        if (event.timeMs < mutableFromTimeMs) {
            combined.push_back(event);
        }
    }
    combined.insert(combined.end(),
                    mutableEvents.begin(), mutableEvents.end());
    events.swap(combined);
}

std::size_t EffectiveInputChangeCount(
        const std::vector<SandboxInputEvent> &baseline,
        const std::vector<SandboxInputEvent> &iterationInputs) {
    const std::size_t common = std::min(baseline.size(), iterationInputs.size());
    std::size_t count = baseline.size() > iterationInputs.size()
            ? baseline.size() - iterationInputs.size()
            : iterationInputs.size() - baseline.size();
    for (std::size_t index = 0u; index < common; ++index) {
        if (!SameInputEvent(baseline[index], iterationInputs[index])) ++count;
    }
    return count;
}

std::size_t EffectiveInputChangeCount(
        const std::vector<SandboxInputEvent> &baseline,
        const MutationWindowPatch &patch) {
    const auto first = std::lower_bound(
            baseline.begin(), baseline.end(), patch.minimumTimeMs,
            [](const SandboxInputEvent &event, std::int64_t timeMs) {
                return event.timeMs < timeMs;
            });
    const auto last = std::upper_bound(
            first, baseline.end(), patch.maximumTimeMs,
            [](std::int64_t timeMs, const SandboxInputEvent &event) {
                return timeMs < event.timeMs;
            });
    const std::size_t prefixCount = static_cast<std::size_t>(
            first - baseline.begin());
    const std::size_t replacedCount = static_cast<std::size_t>(last - first);
    const std::size_t resultSize =
            baseline.size() - replacedCount + patch.events.size();
    const std::size_t common = std::min(baseline.size(), resultSize);
    std::size_t count = baseline.size() > resultSize
            ? baseline.size() - resultSize
            : resultSize - baseline.size();
    for (std::size_t index = prefixCount; index < common; ++index) {
        const SandboxInputEvent *iterationEvent = nullptr;
        const std::size_t patchOffset = index - prefixCount;
        if (patchOffset < patch.events.size()) {
            iterationEvent = &patch.events[patchOffset];
        } else {
            const std::size_t baselineIndex =
                    static_cast<std::size_t>(last - baseline.begin()) +
                    patchOffset - patch.events.size();
            iterationEvent = &baseline[baselineIndex];
        }
        if (!SameInputEvent(baseline[index], *iterationEvent)) ++count;
    }
    return count;
}

std::size_t InputCountAfterWindowPatch(
        const std::vector<SandboxInputEvent> &baseline,
        const MutationWindowPatch &patch) {
    const auto first = std::lower_bound(
            baseline.begin(), baseline.end(), patch.minimumTimeMs,
            [](const SandboxInputEvent &event, std::int64_t timeMs) {
                return event.timeMs < timeMs;
            });
    const auto last = std::upper_bound(
            first, baseline.end(), patch.maximumTimeMs,
            [](std::int64_t timeMs, const SandboxInputEvent &event) {
                return timeMs < event.timeMs;
            });
    return baseline.size() -
            static_cast<std::size_t>(last - first) +
            patch.events.size();
}

std::vector<SandboxInputEvent> ApplyInputWindowPatch(
        const std::vector<SandboxInputEvent> &baseline,
        const MutationWindowPatch &patch) {
    std::vector<SandboxInputEvent> result;
    const auto first = std::lower_bound(
            baseline.begin(), baseline.end(), patch.minimumTimeMs,
            [](const SandboxInputEvent &event, std::int64_t timeMs) {
                return event.timeMs < timeMs;
            });
    const auto last = std::upper_bound(
            first, baseline.end(), patch.maximumTimeMs,
            [](std::int64_t timeMs, const SandboxInputEvent &event) {
                return timeMs < event.timeMs;
            });
    result.reserve(
            baseline.size() - static_cast<std::size_t>(last - first) +
            patch.events.size());
    result.insert(result.end(), baseline.begin(), first);
    result.insert(result.end(), patch.events.begin(), patch.events.end());
    result.insert(result.end(), last, baseline.end());
    return result;
}

bool InputEventsAreCanonical(
        const std::vector<SandboxInputEvent> &events,
        std::uint32_t tickDurationMs) {
    using forevervalidator::experimental::PhysicsSandboxInputValueKind;
    using forevervalidator::experimental::PhysicsSandboxSwitchState;
    std::int64_t previousTimeMs = std::numeric_limits<std::int64_t>::min();
    std::size_t groupBegin = 0u;
    for (std::size_t index = 0u; index < events.size(); ++index) {
        const SandboxInputEvent &event = events[index];
        if (event.timeMs < previousTimeMs ||
            AlignInputTime(event.timeMs, tickDurationMs) != event.timeMs) {
            return false;
        }
        if (event.value.kind == PhysicsSandboxInputValueKind::Analog &&
            !forevervalidator::IsAnalogInputStateValid(event.value.analog)) {
            return false;
        }
        if (event.value.kind == PhysicsSandboxInputValueKind::Switch &&
            event.value.switchState != PhysicsSandboxSwitchState::Released &&
            event.value.switchState != PhysicsSandboxSwitchState::Pressed) {
            return false;
        }
        if (index == 0u || event.timeMs != previousTimeMs) {
            groupBegin = index;
        } else {
            for (std::size_t previous = groupBegin;
                 previous < index; ++previous) {
                if (events[previous].action == event.action) return false;
            }
        }
        previousTimeMs = event.timeMs;
    }
    return true;
}

namespace {
struct HeldControls {
    // All driving axes start neutral. Do not elide control events before
    // the race anchor or fold across an unrecognized action.
    std::array<std::int32_t, 3> held{};
    bool steeringClockArmed = false;
    bool Consume(const SandboxInputEvent &event, bool digitalDrive, bool analogSteer) {
        std::size_t channel;
        std::int32_t value;
        if (analogSteer && event.action == SandboxInputAction::Steer &&
            event.value.kind == PhysicsSandboxInputValueKind::Analog) {
            channel = 0u;
            value = event.value.analog;
        } else if (digitalDrive && (event.action == SandboxInputAction::Brake ||
                    event.action == SandboxInputAction::Accelerate) &&
                   event.value.kind == PhysicsSandboxInputValueKind::Switch) {
            channel = event.action == SandboxInputAction::Accelerate ? 1u : 2u;
            value = event.value.switchState == PhysicsSandboxSwitchState::Pressed ? 1 : 0;
        } else {
            // Fixed commands stay in the trace. The race-running marker
            // flips the clock flag without touching held controls; fence
            // elimination at other unmodeled events.
            if (event.action != SandboxInputAction::RaceRunning)
                held.fill(std::numeric_limits<std::int32_t>::min());
            return true;
        }
        // A nonzero steering value at time zero can lose the timestamp
        // tie to neutral digital steering. The first later analog event
        // activates it even if the numeric value repeats.
        const bool firstPositiveSteer = channel == 0u && event.timeMs > 0 && !steeringClockArmed;
        if (firstPositiveSteer) steeringClockArmed = true;
        const bool changed = held[channel] != value;
        held[channel] = value;
        return changed || firstPositiveSteer;
    }
};

bool HasAction(const std::vector<SandboxInputEvent> &events, SandboxInputAction action) {
    return std::any_of(events.begin(), events.end(), [action](const auto &event) {
        return event.action == action;
    });
}

bool SameControlTrace(std::vector<SandboxInputEvent>::const_iterator lhs,
                      std::vector<SandboxInputEvent>::const_iterator lhsEnd,
                      std::vector<SandboxInputEvent>::const_iterator rhs,
                      std::vector<SandboxInputEvent>::const_iterator rhsEnd,
                      HeldControls first, bool digitalDrive, bool analogSteering) {
    HeldControls second = first;
    while (true) {
        while (lhs != lhsEnd && !first.Consume(*lhs, digitalDrive, analogSteering))
            ++lhs;
        while (rhs != rhsEnd && !second.Consume(*rhs, digitalDrive, analogSteering))
            ++rhs;
        if (lhs == lhsEnd || rhs == rhsEnd)
            return lhs == lhsEnd && rhs == rhsEnd;
        if (!SameInputEvent(*lhs++, *rhs++))
            return false;
    }
}
}  // namespace

void DropRepeatedRaceControls(std::vector<SandboxInputEvent> &events,
                               std::uint32_t tickDurationMs) {
    if (!InputEventsAreCanonical(events, tickDurationMs)) return;
    const bool digitalDrive = !HasAction(events, SandboxInputAction::Gas);
    const bool analogSteering = !HasAction(events, SandboxInputAction::SteerLeft) &&
                               !HasAction(events, SandboxInputAction::SteerRight);
    if (!digitalDrive && !analogSteering) return;
    HeldControls controls;
    const auto anchor = std::find_if(events.cbegin(), events.cend(), [](const auto &event) {
        return event.action == SandboxInputAction::RaceRunning;
    });
    if (anchor == events.cend()) return;

    // Learn held controls before the race marker, but never remove them.
    // Leave either mixed input family alone; unmodelled events fence the
    // reduction. For pure analog, HeldControls keeps its first positive
    // timestamp, even if its value repeats time zero.
    const auto consume = [&](const SandboxInputEvent &event) {
        const auto action = event.action;
        if (!analogSteering && (action == SandboxInputAction::Steer ||
                                action == SandboxInputAction::SteerLeft ||
                                action == SandboxInputAction::SteerRight)) return true;
        return controls.Consume(event, digitalDrive, analogSteering);
    };
    auto read = std::next(anchor);
    for (auto it = events.cbegin(); it != read; ++it) consume(*it);
    auto write = events.begin() + (read - events.cbegin());
    for (; read != events.cend(); ++read)
        if (consume(*read)) *write++ = *read;
    events.erase(write, events.end());
}

void DropOverriddenSteeringKeys(std::vector<SandboxInputEvent> &events,
                                std::uint32_t tickDurationMs) {
    using forevervalidator::experimental::PhysicsSandboxInputValueKind;
    using forevervalidator::experimental::PhysicsSandboxSwitchState;
    const auto anchor = std::find_if(events.cbegin(), events.cend(), [](const auto &event) {
        return event.action == SandboxInputAction::RaceRunning;
    });
    if (anchor == events.cend() || tickDurationMs == 0u) return;
    const std::int64_t origin = anchor->timeMs;
    const std::int64_t duration = tickDurationMs;
    // the tick that reads an event of the race
    const auto tick = [&](const SandboxInputEvent &event) {
        return (event.timeMs - origin + duration - 1) / duration;
    };
    std::array<bool, 2> held{};
    std::size_t write = 0u;
    for (std::size_t read = 0u; read < events.size(); ++read) {
        const SandboxInputEvent event = events[read];
        const bool left = event.action == SandboxInputAction::SteerLeft;
        if ((left || event.action == SandboxInputAction::SteerRight) &&
            event.value.kind == PhysicsSandboxInputValueKind::Switch) {
            const bool pressed = event.value.switchState != PhysicsSandboxSwitchState::Released;
            const bool repeats = std::exchange(held[left ? 0u : 1u], pressed) == pressed;
            // The newest input steers, so the event would only make the key
            // newer, and the steer after it is newer still.
            bool overridden = false;
            for (std::size_t next = read + 1u;
                 repeats && !overridden && event.timeMs > origin && next < events.size() &&
                 tick(events[next]) == tick(event); ++next) {
                overridden = events[next].action == SandboxInputAction::Steer &&
                        events[next].value.kind == PhysicsSandboxInputValueKind::Analog &&
                        events[next].timeMs > event.timeMs;
            }
            if (overridden) continue;
        }
        events[write++] = event;
    }
    events.resize(write);
}

DrivingInputTrace::DrivingInputTrace(const std::vector<SandboxInputEvent> &baseline,
                                     std::uint32_t tickDurationMs)
    : baseline_(baseline),
      tickDurationMs_(tickDurationMs),
      valid_(InputEventsAreCanonical(baseline, tickDurationMs)),
      digitalDrive_(!HasAction(baseline, SandboxInputAction::Gas)),
      analogSteering_(!HasAction(baseline, SandboxInputAction::SteerLeft) &&
                      !HasAction(baseline, SandboxInputAction::SteerRight)) {}

bool DrivingInputTrace::Same(const std::vector<SandboxInputEvent> &candidate) const {
    // Mutators currently edit only three channels, but the public interface
    // also allows custom/non-driving events. Do not assume their kind.
    if (!valid_ || !InputEventsAreCanonical(candidate, tickDurationMs_) ||
        (digitalDrive_ && HasAction(candidate, SandboxInputAction::Gas)) ||
        (analogSteering_ && (HasAction(candidate, SandboxInputAction::SteerLeft) ||
                             HasAction(candidate, SandboxInputAction::SteerRight)))) {
        return false;
    }
    return SameControlTrace(baseline_.cbegin(), baseline_.cend(),
                            candidate.cbegin(), candidate.cend(), {},
                            digitalDrive_, analogSteering_);
}

bool DrivingInputTrace::Same(const MutationWindowPatch &candidate) const {
    if (!valid_ || !InputEventsAreCanonical(candidate.events, tickDurationMs_) ||
        (!candidate.events.empty() &&
            (candidate.events.front().timeMs < candidate.minimumTimeMs ||
             candidate.events.back().timeMs > candidate.maximumTimeMs)) ||
        (digitalDrive_ && HasAction(candidate.events, SandboxInputAction::Gas)) ||
        (analogSteering_ && (HasAction(candidate.events, SandboxInputAction::SteerLeft) ||
                             HasAction(candidate.events, SandboxInputAction::SteerRight)))) {
        return false;
    }
    if (!windowStart_ || windowStart_->timeMs != candidate.minimumTimeMs) {
        const auto first = std::lower_bound(baseline_.cbegin(), baseline_.cend(), candidate.minimumTimeMs,
            [](const auto &event, std::int64_t time) { return event.timeMs < time; });
        HeldControls prefix;
        for (auto it = baseline_.cbegin(); it != first; ++it)
            prefix.Consume(*it, digitalDrive_, analogSteering_);
        windowStart_ = WindowStart{candidate.minimumTimeMs,
            static_cast<std::size_t>(first - baseline_.cbegin()), prefix.held, prefix.steeringClockArmed};
    }
    const auto begin = baseline_.cbegin() + static_cast<std::ptrdiff_t>(windowStart_->offset);
    const auto end = std::upper_bound(begin, baseline_.cend(), candidate.maximumTimeMs,
        [](std::int64_t time, const auto &event) { return time < event.timeMs; });
    return SameControlTrace(begin, end, candidate.events.cbegin(), candidate.events.cend(),
                            HeldControls{windowStart_->held, windowStart_->steeringClockArmed},
                            digitalDrive_, analogSteering_);
}

AnalogInputState SteeringStateAt(
        const std::vector<SandboxInputEvent> &events,
        std::int64_t timeMs) {
    AnalogInputState state = 0;
    std::int64_t bestTime = std::numeric_limits<std::int64_t>::min();
    for (const SandboxInputEvent &event : events) {
        if (event.action != SandboxInputAction::Steer ||
            event.value.kind != PhysicsSandboxInputValueKind::Analog ||
            event.timeMs > timeMs || event.timeMs < bestTime) {
            continue;
        }
        state = event.value.analog;
        bestTime = event.timeMs;
    }
    return state;
}

bool SwitchStateAt(const std::vector<SandboxInputEvent> &events,
                   SandboxInputAction action,
                   std::int64_t timeMs) {
    bool state = false;
    std::int64_t bestTime = std::numeric_limits<std::int64_t>::min();
    for (const SandboxInputEvent &event : events) {
        if (event.action != action ||
            event.value.kind != PhysicsSandboxInputValueKind::Switch ||
            event.timeMs > timeMs || event.timeMs < bestTime) {
            continue;
        }
        state = event.value.switchState !=
                PhysicsSandboxSwitchState::Released;
        bestTime = event.timeMs;
    }
    return state;
}

}  // namespace forevertas
