#ifndef FOREVERTAS_EVALUATORS_VELOCITY_EVALUATOR_H
#define FOREVERTAS_EVALUATORS_VELOCITY_EVALUATOR_H

#include "evaluators/iteration_evaluator.h"
#include "searches/option_configuration.h"

#include <memory>
#include <optional>
#include <string>

namespace forevertas {

OptionSettings DefaultVelocityOptionSettings();
std::optional<std::string> ValidateVelocityOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs);
std::unique_ptr<IterationEvaluator> CreateVelocityEvaluator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs);

// This built-in uses only the replay state, never search time or draw ID.
bool CanReuseVelocityScore(const IterationEvaluator &evaluator);

}  // namespace forevertas

#endif
