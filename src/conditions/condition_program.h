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

struct ConditionExecutionContext {
    std::uint64_t iterations = 0u;
    double lastImprovementTimeSeconds = 0.0;
    double lastRestartTimeSeconds = 0.0;
    double currentTimeSeconds = 0.0;
};

class ConditionProgram {
public:
    bool Evaluate(
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &current,
            const ConditionExecutionContext &context) const;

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
