#ifndef FOREVERTAS_EVALUATORS_SCRIPTED_TARGET_EVALUATOR_H
#define FOREVERTAS_EVALUATORS_SCRIPTED_TARGET_EVALUATOR_H

#include "evaluators/iteration_evaluator.h"
#include "searches/option_configuration.h"

#include <memory>
#include <optional>
#include <string>

#include <forevervalidator/experimental/physics_sandbox.h>

namespace forevertas {

OptionSettings DefaultScriptedTargetOptionSettings();
std::optional<std::string> ValidateScriptedTargetOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs);
bool ScriptedTargetUsesPitchAndLapsOf052(const OptionSettings &settings, std::uint32_t tickDurationMs);
bool ScriptedTargetUsesBodyAngularVelocity(const OptionSettings &settings, std::uint32_t tickDurationMs);
bool ScriptedTargetUsesSearchClock(const OptionSettings &settings, std::uint32_t tickDurationMs);
bool ScriptedTargetUsesStuntPoints(const OptionSettings &settings, std::uint32_t tickDurationMs);
bool ScriptedTargetUsesCarTriggerDistance(const OptionSettings &settings, std::uint32_t tickDurationMs);
// entry_time or entry_speed, and (unless `entriesOnly`) the distance to a shape.
bool ScriptedTargetUsesTriggerZones(const OptionSettings &settings, std::uint32_t tickDurationMs, bool entriesOnly);
std::uint32_t ScriptedTargetTemporalPredicateCount(const OptionSettings &settings, std::uint32_t tickDurationMs);
// What a search on a graphics card or on several devices holds of a custom
// target (the CPU alone: any).
inline constexpr std::size_t kSharedScriptedTargetOperations = 2048u;
struct ScriptedTargetSize {
    std::size_t lines = 0u;
    std::size_t operations = 0u;   // of all lines together, and one for each line beyond the 16th
};
ScriptedTargetSize MeasureScriptedTarget(const OptionSettings &settings, std::uint32_t tickDurationMs);
std::unique_ptr<IterationEvaluator> CreateScriptedTargetEvaluator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs);
forevervalidator::experimental::PhysicsSandboxCudaScriptedEvaluator
BuildCudaScriptedTargetEvaluator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs);

}  // namespace forevertas

#endif
