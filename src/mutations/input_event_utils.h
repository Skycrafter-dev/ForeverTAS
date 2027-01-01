#ifndef FOREVERTAS_MUTATIONS_INPUT_EVENT_UTILS_H
#define FOREVERTAS_MUTATIONS_INPUT_EVENT_UTILS_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <forevervalidator/experimental/physics_sandbox.h>
#include <forevervalidator/input_state.h>

namespace forevertas {

struct MutationWindowPatch;

using AnalogInputState = forevervalidator::AnalogInputState;
using SandboxInputEvent =
        forevervalidator::experimental::PhysicsSandboxInputEvent;
using SandboxInputAction =
        forevervalidator::experimental::PhysicsSandboxInputAction;

inline constexpr AnalogInputState kAnalogInputMinimum =
        forevervalidator::kAnalogInputMinimum;
inline constexpr AnalogInputState kAnalogInputMaximum =
        forevervalidator::kAnalogInputMaximum;
inline constexpr AnalogInputState kAnalogInputScale =
        forevervalidator::kAnalogInputScale;

std::int64_t AlignInputTime(std::int64_t timeMs,
                            std::uint32_t tickDurationMs);
AnalogInputState SaturateAnalogInputState(std::int64_t value);
bool SameInputEvent(const SandboxInputEvent &left,
                    const SandboxInputEvent &right);
// The fixed events, then each other event not already there, in time order
// (the fixed first among events of one time). Linear in the events: runs
// can have hundreds of thousands.
std::vector<SandboxInputEvent> MergeInputEvents(
        std::vector<SandboxInputEvent> fixed,
        std::vector<SandboxInputEvent> others);
// The events from that time on: those a search may change.
std::vector<SandboxInputEvent> MutableInputEvents(
        const std::vector<SandboxInputEvent> &events,
        std::int64_t mutableFromTimeMs);

void NormalizeInputEvents(std::vector<SandboxInputEvent> &events,
                          std::uint32_t tickDurationMs);
void ConvertKeyboardSteeringToAnalog(
        std::vector<SandboxInputEvent> &events);
void NormalizeMutableInputEvents(
        std::vector<SandboxInputEvent> &events,
        const std::vector<SandboxInputEvent> &baseline,
        std::uint32_t tickDurationMs,
        std::int64_t mutableFromTimeMs);
std::size_t EffectiveInputChangeCount(
        const std::vector<SandboxInputEvent> &baseline,
        const std::vector<SandboxInputEvent> &iterationInputs);
std::size_t EffectiveInputChangeCount(
        const std::vector<SandboxInputEvent> &baseline,
        const MutationWindowPatch &patch);
std::size_t InputCountAfterWindowPatch(
        const std::vector<SandboxInputEvent> &baseline,
        const MutationWindowPatch &patch);
std::vector<SandboxInputEvent> ApplyInputWindowPatch(
        const std::vector<SandboxInputEvent> &baseline,
        const MutationWindowPatch &patch);
bool InputEventsAreCanonical(
        const std::vector<SandboxInputEvent> &events,
        std::uint32_t tickDurationMs);

// Race result presentation only (never Stunts). Remove repeated held
// values, preserving timestamps when digital pedals compete with analog gas,
// or analog steering competes with keyboard steering.
void DropRepeatedRaceControls(std::vector<SandboxInputEvent> &events,
                               std::uint32_t tickDurationMs);

// Race result presentation only (never Stunts). Remove left and right key events
// that repeat what the key already does when a newer steer in the same tick
// decides the steering: the keys a segmented search puts back after a changed
// part, in a run that may never have used them. `events` are in time order.
void DropOverriddenSteeringKeys(std::vector<SandboxInputEvent> &events,
                                std::uint32_t tickDurationMs);

// Conservative proof of identical held driving controls and identical
// opaque / trigger events. Callers establish deterministic race playback
// and cache this for the base of a fixed search window.
class DrivingInputTrace {
public:
    DrivingInputTrace(const std::vector<SandboxInputEvent> &baseline,
                      std::uint32_t tickDurationMs);
    bool Same(const std::vector<SandboxInputEvent> &candidate) const;
    bool Same(const MutationWindowPatch &candidate) const;

private:
    const std::vector<SandboxInputEvent> &baseline_;
    std::uint32_t tickDurationMs_;
    bool valid_;
    bool digitalDrive_;
    bool analogSteering_;
    struct WindowStart {
        std::int64_t timeMs;
        std::size_t offset;
        std::array<std::int32_t, 3> held;
        bool steeringClockArmed;
    };
    mutable std::optional<WindowStart> windowStart_;
};

AnalogInputState SteeringStateAt(
        const std::vector<SandboxInputEvent> &events,
        std::int64_t timeMs);
bool SwitchStateAt(const std::vector<SandboxInputEvent> &events,
                   SandboxInputAction action,
                   std::int64_t timeMs);

}  // namespace forevertas

#endif
