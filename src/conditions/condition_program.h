#ifndef FOREVERTAS_CONDITIONS_CONDITION_PROGRAM_H
#define FOREVERTAS_CONDITIONS_CONDITION_PROGRAM_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <forevervalidator/experimental/physics_sandbox.h>

namespace forevertas {

struct ConditionVariable {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    bool vector = false;
};

using ConditionVariables = std::unordered_map<std::string, ConditionVariable>;

// A box, shape or car pose of the map (its triggers), as the conditions name
// it: inside(box1), distance(car.position, shape2). A name matches whatever
// its case and spaces ("box1" is "Box 1"); a quoted one is the exact name.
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

struct ConditionExecutionContext {
    std::uint64_t iterations = 0u;
    double lastImprovementTimeSeconds = 0.0;
    double lastRestartTimeSeconds = 0.0;
    double currentTimeSeconds = 0.0;
};

// A run's windowed rules (`always A-B:`, `once A-B:`) as its ticks go by.
struct ConditionWindowState {
    std::uint32_t met = 0u;   // the `once` rules met, bits by index
    bool failed = false;      // an `always` rule failed, or a `once` rule's window ended unmet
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
};

struct ConditionCompileResult {
    std::optional<ConditionProgram> program;
    std::optional<std::string> error;
};

class ScalarExpressionProgram {
public:
    std::optional<double> Evaluate(
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &current,
            const ConditionExecutionContext &context) const;

    std::vector<forevervalidator::experimental::
                        PhysicsSandboxCudaConditionInstruction>
            instructions;
};

struct ScalarExpressionCompileResult {
    std::optional<ScalarExpressionProgram> program;
    std::optional<std::string> error;
};

// The car's yaw, pitch and roll in radians, from its rotation quaternion, as
// the conditions read car.yaw, car.pitch and car.roll.
struct ConditionCarAngles {
    double yaw = 0.0;
    double pitch = 0.0;
    double roll = 0.0;
};
ConditionCarAngles CarAnglesFromRotation(float x, float y, float z, float w);

ScalarExpressionCompileResult CompileScalarExpression(
        const std::string &source,
        const ConditionVariables &variables = {},
        const ConditionTriggers &triggers = {});

// One value of the telemetry (in its braces): an expression of the
// conditions' language or a comparison (1 when it holds), where the
// telemetry-only names (ConditionSymbol::telemetryOnly) read `telemetry`
// (by their names; a missing one is unavailable).
ScalarExpressionCompileResult CompileTelemetryExpression(
        const std::string &source,
        const ConditionVariables &telemetry,
        const ConditionTriggers &triggers = {});

ConditionCompileResult CompileConditionScript(
        const std::string &source,
        const ConditionVariables &variables = {},
        const ConditionTriggers &triggers = {});

}  // namespace forevertas

#endif
