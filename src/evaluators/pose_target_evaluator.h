#ifndef FOREVERTAS_EVALUATORS_POSE_TARGET_EVALUATOR_H
#define FOREVERTAS_EVALUATORS_POSE_TARGET_EVALUATOR_H

#include "evaluators/iteration_evaluator.h"
#include "searches/option_configuration.h"

#include <memory>
#include <optional>
#include <string>

namespace forevertas {

struct PoseSecondaryOptions {
    forevervalidator::experimental::pose_secondary::Mode mode =
            forevervalidator::experimental::pose_secondary::Mode::Off;
    double tolerance = 0.1;
};

std::optional<PoseSecondaryOptions> ReadPoseSecondaryOptions(const OptionSettings &settings);
std::optional<double> PoseErrorAt(
        const OptionSettings &settings,
        const forevervalidator::experimental::PhysicsSandboxStateView &state);
double PoseSecondaryMetricFromRank(
        forevervalidator::experimental::pose_secondary::Mode mode, double rank, double timeMs);
std::string DescribePoseEvaluation(
        double rank, double poseError, double positionError, double rotationError, double timeMs,
        forevervalidator::experimental::pose_secondary::Mode mode);

OptionSettings DefaultPoseTargetOptionSettings();
std::optional<std::string> ValidatePoseTargetOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs);
std::unique_ptr<IterationEvaluator> CreatePoseTargetEvaluator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs);

}  // namespace forevertas

#endif
