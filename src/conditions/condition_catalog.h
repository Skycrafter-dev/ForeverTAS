#ifndef FOREVERTAS_CONDITIONS_CONDITION_CATALOG_H
#define FOREVERTAS_CONDITIONS_CONDITION_CATALOG_H

#include <forevervalidator/experimental/physics_sandbox.h>

#include <optional>
#include <string>
#include <vector>

namespace forevertas {

struct ConditionSymbol {
    std::string name;
    std::vector<std::string> aliases;
    std::string type;
    std::string units;
    std::string description;
    forevervalidator::experimental::PhysicsSandboxCudaConditionValue value;
    int component = 0;
    bool conditionsOnly = false;
    // Only the viewer's telemetry has it (the camera, the target's readout):
    // its value comes from the viewer (TelemetryValues), never from a search.
    // Type "text" is shown as written, alone in its braces.
    bool telemetryOnly = false;
    // car.prev.NAME of a car or wheel value: NAME as the previous tick left
    // it (the body's have Previous* values of their own).
    bool previous = false;
    // This same value on the car at the last accepted scoring frame.
    bool lastImprovement = false;
    // The run's Stunts total (Stunts maps), on every local engine.
    bool stuntPoints = false;
    // A name for a number (surface.ice): this one, never read from the car.
    std::optional<double> constant = std::nullopt;
};

struct ConditionFunction {
    std::string name;
    std::vector<std::string> aliases;
    std::string type;
    std::string units;
    std::string description;
    std::string example;
    bool conditionsOnly = false;
    bool needsPointTarget = false;
    // conditions and the telemetry, not custom targets (a yes or no, not a value)
    bool notInCustomTargets = false;
    // (reads the run's earlier ticks: the telemetry has only the shown one)
    bool notInTelemetry = false;
    // Custom targets alone
    bool customTargetsOnly = false;
};

const std::vector<ConditionSymbol> &ConditionSymbols();
const std::vector<ConditionFunction> &ConditionFunctions();

}  // namespace forevertas
#endif
