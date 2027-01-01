#ifndef FOREVERTAS_CONDITIONS_CONDITION_PROGRAM_H
#define FOREVERTAS_CONDITIONS_CONDITION_PROGRAM_H

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <forevervalidator/experimental/physics_sandbox.h>
#include <forevervalidator/experimental/temporal_history.h>

namespace forevertas {

class CarTriggerDistances;

struct ConditionVariable {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    bool vector = false;
};

using ConditionVariables = std::unordered_map<std::string, ConditionVariable>;

// A box, shape or car pose of the map (its triggers), as the conditions name
// it: inside(box1), distance(car.position, shape2). A name matches whatever
// the case of A to Z and its spaces ("box1" is "Box 1"), quoted or not.
struct ConditionTrigger {
    enum class Kind { Box, Shape, Pose };
    Kind kind = Kind::Box;
    std::string name;
    // box: its center; shape: its origin; pose: its position
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    // box: its size along each axis
    double sizeX = 0.0;
    double sizeY = 0.0;
    double sizeZ = 0.0;
    // box: how it is turned, in degrees (BoxAxesFromDegrees)
    double yawDegrees = 0.0;
    double pitchDegrees = 0.0;
    double rollDegrees = 0.0;
    // shape: its plane (0 xy, 1 xz, 2 yz), its depth along the plane's
    // normal from the origin, and its corners in the plane from the origin
    int plane = 0;
    double depth = 0.0;
    std::vector<std::pair<double, double>> polygon;
};

using ConditionTriggers = std::vector<ConditionTrigger>;

// A trigger's name as a condition can say it: box1 for "Box 1", in quotes when
// it has anything but the letters A to Z, numbers and spaces ("Départ").
std::string ConditionTriggerName(std::string_view name);
// Whether the conditions take the two names for the same trigger's.
bool SameConditionTriggerName(std::string_view a, std::string_view b);

// The triggers as text, for a custom target's settings ("triggers"): it is
// compiled where it runs, which may be another computer.
std::string EncodeConditionTriggers(const ConditionTriggers &triggers);
ConditionTriggers DecodeConditionTriggers(std::string_view text);

// Returns a view of one line, retaining comment markers inside quoted names.
std::string_view StripScriptComment(std::string_view line);

// The script with each /* ... */ comment (over any number of lines) made
// spaces, its line breaks kept, so lines and columns stay where they were.
// Markers inside quoted names or after # and // are left.
std::string BlankBlockComments(std::string_view source);

// Named values in a script: `let NAME = VALUE` (a number, a vector or any
// expression, which may use the names defined above it). Later lines read
// NAME as (VALUE); a later `let` of the same name replaces it from there on.
// The let lines become empty, so line numbers stay. Saved targets and
// conditions show some of them as inputs (each a let line's value).
struct ScriptLet {
    std::string name;       // as written
    std::string value;      // as written
    std::size_t line = 0;   // from 1
};
struct ScriptLetsResult {
    std::string expanded;
    std::vector<ScriptLet> lets;
    std::optional<std::string> error;   // "line N: ..."
};
ScriptLetsResult ExpandScriptLets(const std::string &source);
// The script with the value of every `let NAME = ...` line of that name (in
// lines [fromLine, toLine], from 1; 0 = to the end) replaced.
std::string SetScriptLet(const std::string &source, const std::string &name, const std::string &value,
                         std::size_t fromLine = 1, std::size_t toLine = 0);

// A condition value read by the native judge at the accepted scoring tick.
struct NativeConditionReading {
    forevervalidator::experimental::PhysicsSandboxCudaConditionValue source;
    ConditionVariable value;
};

struct ConditionExecutionContext {
    std::uint64_t iterations = 0u;
    double lastImprovementTimeSeconds = 0.0;
    double lastRestartTimeSeconds = 0.0;
    double currentTimeSeconds = 0.0;
    const forevervalidator::experimental::PhysicsSandboxStateView *lastImprovementState = nullptr;
    // The base is the first reference: only independent rules can score it.
    bool seedLastImprovement = false;
    // The device's judge owns this snapshot. Keep it alive for asynchronous
    // exact verification even after the next improvement.
    std::shared_ptr<const std::vector<NativeConditionReading>> lastImprovementNativeReadings = nullptr;
};

// A run's windowed rules (`always A-B:`, `once A-B:`) as its ticks go by.
struct ConditionWindowState {
    std::uint32_t met = 0u;   // the `once` rules met, bits by index
    bool failed = false;      // an `always` rule failed, or a `once` rule's window ended unmet
    // The rules' reads of the latest ticks: none, or one history once a tick
    // of rules that have some went by.
    std::vector<forevervalidator::experimental::TemporalHistory> history;
};

class ConditionProgram {
public:
    // The plain rules (every line without a window): whether a tick counts.
    bool Evaluate(
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &current,
            const ConditionExecutionContext &context) const;
    bool HasWindows() const { return !cuda.windows.empty(); }
    std::uint32_t TemporalPredicateCount() const { return temporalCount_; }
    bool HasTemporalPredicates() const { return temporalCount_ != 0u; }
    // Called at the two program ingestion points: the local compiler and
    // remote decoder. No bytecode scan on ordinary legacy scoring ticks.
    bool RefreshTemporalMetadata();
    std::int64_t FirstTemporalScoringTickMs(std::int64_t startMs, std::uint32_t tickDurationMs) const;

    // These rules cannot share a verdict between attempts, even if the
    // underlying car state is identical.
    bool WindowsUseAttemptContext() const;
    bool UsesSearchClock() const;
    bool UsesAttemptNumber() const;
    bool ReadsDriveOnly() const;
    bool ReadsCarCondition() const;
    bool ReadsWheelShapes() const;
    // The first physics tick that can be observed by any window.
    std::int64_t FirstWindowTickMs(std::uint32_t tickDurationMs) const;
    bool UsesLastImprovementState() const;
    // Stable first-use order, one read per source even if the script uses
    // both a vector and a component of it. Values are captured by the engine
    // which judged the accepted candidate, not rederived from a later replay.
    std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionValue>
            LastImprovementReads() const;
    // CPU judge only: caller supplies the actual accepted scoring tick. Device
    // judges must forward their own captured values rather than replaying them.
    std::vector<NativeConditionReading> ReadLastImprovementState(
            const forevervalidator::experimental::PhysicsSandboxStateView &acceptedScoringTick) const;
    // nullptr seeds the initial baseline, bypassing only dependent rules.
    // Once there is a reference, a missing or mismatched native reading
    // fails instead of turning an unavailable accepted value into zero.
    std::optional<forevervalidator::experimental::PhysicsSandboxCudaConditionProgram>
            BakeLastImprovementReferences(const std::vector<NativeConditionReading> *accepted) const;
    bool UsesStuntPoints() const;
    bool UsesCarTriggerDistance() const;
    void BindCarTriggerDistances(std::shared_ptr<const CarTriggerDistances> geometry, bool strict = true);
    // The latest window's end (race ms): runs are followed at least that far.
    std::int64_t WindowsEndMs() const;
    // One tick of a run: updates `state` with the windowed rules on it, and
    // returns whether the tick counts (the plain rules hold, the run hasn't
    // failed).
    bool Tick(const forevervalidator::experimental::PhysicsSandboxStateView &previous,
              const forevervalidator::experimental::PhysicsSandboxStateView &current,
              const ConditionExecutionContext &context, ConditionWindowState &state) const;
    // At a run's end: whether its windowed rules held (no `always` failed,
    // every `once` met). A run that doesn't has no score.
    bool Met(const ConditionWindowState &state) const;

    forevervalidator::experimental::PhysicsSandboxCudaConditionProgram
            cuda;

private:
    std::shared_ptr<const CarTriggerDistances> carTriggerDistances_;
    std::uint32_t temporalCount_ = 0u;
    std::uint32_t temporalScalarCount_ = 0u;
    std::uint32_t temporalPlainLength_ = 0u;
    std::uint32_t temporalWindowLengths_[forevervalidator::experimental::PhysicsSandboxCudaMaximumConditionWindows]{};
};

// The same postfix type and bounded-stack check used by the source compiler.
std::optional<std::string> ValidateConditionInstructionTypes(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions);

struct ConditionCompileResult {
    std::optional<ConditionProgram> program;
    std::optional<std::string> error;
};

class ScalarExpressionProgram {
public:
    // A result above `enough` may be any number above it: what a search that
    // wants less than `enough` needs to know, and often much cheaper.
    std::optional<double> Evaluate(
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &current,
            const ConditionExecutionContext &context,
            double enough = std::numeric_limits<double>::infinity()) const;

    // Accumulate at every native tick between scoring bounds, including
    // ticks excluded by an external Condition. Only Observe may score.
    void AdvanceTemporal(const forevervalidator::experimental::PhysicsSandboxStateView &previous,
                         const forevervalidator::experimental::PhysicsSandboxStateView &current,
                         const ConditionExecutionContext &context,
                         forevervalidator::experimental::TemporalHistory &history) const;
    std::optional<double> ReadTemporal(
            const forevervalidator::experimental::PhysicsSandboxStateView &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView &current,
            const ConditionExecutionContext &context,
            const forevervalidator::experimental::TemporalHistory &history) const;

    void BindCarTriggerDistances(std::shared_ptr<const CarTriggerDistances> geometry, bool strict = true);
    std::vector<forevervalidator::experimental::
                        PhysicsSandboxCudaConditionInstruction>
            instructions;

private:
    std::shared_ptr<const CarTriggerDistances> carTriggerDistances_;
};

struct ScalarExpressionCompileResult {
    std::optional<ScalarExpressionProgram> program;
    std::optional<std::string> error;
};

// The car's yaw, pitch and roll in radians, from its rotation quaternion, as
// the conditions read car.yaw, car.pitch and car.roll: the roll within 90
// degrees, the pitch up to 180.
struct ConditionCarAngles {
    double yaw = 0.0;
    double pitch = 0.0;
    double roll = 0.0;
};
ConditionCarAngles CarAnglesFromRotation(float x, float y, float z, float w);
double CarYawFromRotation(float x, float y, float z, float w);
double CarPitchFromRotation(float x, float y, float z, float w);
double CarRollFromRotation(float x, float y, float z, float w);

// Whether an expression reads anything (the car, the race, the search), or
// is a constant.
bool ReadsState(const std::vector<
        forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions);

// `customTarget`: a line of a Custom target, which can also use first(),
// entry_time() and entry_speed().
ScalarExpressionCompileResult CompileScalarExpression(
        const std::string &source,
        const ConditionVariables &variables = {},
        const ConditionTriggers &triggers = {},
        bool customTarget = false);

// One value of the telemetry (in its braces): an expression of the
// conditions' language or a comparison (1 when it holds), where the
// telemetry-only names (ConditionSymbol::telemetryOnly) read `telemetry`
// (by their names; a missing one is unavailable).
ScalarExpressionCompileResult CompileTelemetryExpression(
        const std::string &source,
        const ConditionVariables &telemetry,
        const ConditionTriggers &triggers = {});

bool UsesSearchClock(const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction>& instructions);
// Whether they read nothing of a state but what PhysicsSandboxTicks::Read puts
// there, and whether some of it only after KeepCarCondition or KeepWheelShapes.
bool ReadsDriveOnly(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions);
bool ReadsCarCondition(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions);
bool ReadsWheelShapes(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions);
bool UsesAttemptNumber(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions);
// Whether car.yaw, car.pitch, car.roll or car.cps is read, whose values are
// others since 0.5.2 (a pitch up to 180 degrees; laps count as checkpoints).
bool UsesPitchAndLapsOf052(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions);
bool UsesBodyAngularVelocity(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions);
// Reads of the latest ticks: ticks_at_least, ticks_ago, sum_ticks and
// max_ticks (all of them, and those that keep values).
std::uint32_t CountTemporalPredicates(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions);
std::uint32_t CountTemporalScalars(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions);

bool UsesStuntPoints(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions);
bool UsesCarTriggerDistance(
        const std::vector<forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction> &instructions);
std::optional<int> CarTriggerDistanceSlot(
        const forevervalidator::experimental::PhysicsSandboxCudaConditionInstruction &instruction);

ConditionCompileResult CompileConditionScript(
        const std::string &source,
        const ConditionVariables &variables = {},
        const ConditionTriggers &triggers = {});

}  // namespace forevertas

#endif
