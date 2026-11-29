#ifndef FOREVERTAS_CONDITIONS_CONDITION_PROGRAM_H
#define FOREVERTAS_CONDITIONS_CONDITION_PROGRAM_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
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
        const ConditionVariables &variables = {});

// One value of the telemetry (in its braces): an expression of the
// conditions' language or a comparison (1 when it holds), where the
// telemetry-only names (ConditionSymbol::telemetryOnly) read `telemetry`
// (by their names; a missing one is unavailable).
ScalarExpressionCompileResult CompileTelemetryExpression(
        const std::string &source,
        const ConditionVariables &telemetry);

ConditionCompileResult CompileConditionScript(
        const std::string &source,
        const ConditionVariables &variables = {});

}  // namespace forevertas

#endif
