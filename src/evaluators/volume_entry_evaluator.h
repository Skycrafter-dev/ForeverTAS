#ifndef FOREVERTAS_EVALUATORS_VOLUME_ENTRY_EVALUATOR_H
#define FOREVERTAS_EVALUATORS_VOLUME_ENTRY_EVALUATOR_H

#include "evaluators/iteration_evaluator.h"
#include "searches/option_configuration.h"

#include <memory>
#include <optional>
#include <string>

namespace forevertas {

OptionSettings DefaultVolumeEntryOptionSettings();
std::optional<std::string> ValidateVolumeEntryOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs);
// The box's yaw, pitch and roll in degrees; 0 in settings from before boxes
// could turn. Empty when one is not a number.
struct BoxAngles {
    double yaw = 0.0;
    double pitch = 0.0;
    double roll = 0.0;
    bool turned() const { return yaw != 0.0 || pitch != 0.0 || roll != 0.0; }
};
std::optional<BoxAngles> ReadBoxAngles(const OptionSettings &settings);
std::unique_ptr<IterationEvaluator> CreateVolumeEntryEvaluator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs);

}  // namespace forevertas

#endif
