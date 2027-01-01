#include "evaluators/point_target_evaluator.h"

#include "evaluators/evaluator_utils.h"
#include "searches/option_settings_utils.h"

#include <cmath>
#include <stdexcept>

namespace forevertas {
namespace {

struct PointSettings {
    std::int64_t minimumTimeMs = 0;
    std::int64_t maximumTimeMs = 0;
    EvaluationVector3 target;
};

class PointSession final : public IterationEvaluationSession {
public:
    std::unique_ptr<IterationEvaluationSession> Clone() const override {
        return std::make_unique<PointSession>(*this);
    }

    explicit PointSession(EvaluationVector3 target) : target_(target) {}

    std::optional<EvaluationSample> Observe(
            const std::optional<
                    forevervalidator::experimental::PhysicsSandboxStateView>
                    &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &current) override {
        static_cast<void>(previous);
        const double distance = Distance(PositionOf(current), target_);
        const double timeMs = static_cast<double>(current.timeMs);
        return EvaluationSample{
                distance, timeMs,
                EvaluationDescription::Later([distance, timeMs] {
                    return MetricDescription("Point distance", distance, "m", timeMs);
                })};
    }

    bool IsWorse(const forevervalidator::experimental::PhysicsSandboxStateView &current,
                 const EvaluationSample &incumbent) const override {
        return IsWorseAt(PositionOf(current), incumbent);
    }

    std::size_t WorseTicks(const forevervalidator::experimental::PhysicsSandboxTicks &ticks,
                           std::size_t first, std::size_t last,
                           const EvaluationSample &incumbent) const override {
        return CountWorseTicks(ticks, first, last,
                               [&](const EvaluationVector3 &position, const EvaluationVector3 &) {
                                   return IsWorseAt(position, incumbent);
                               });
    }

private:
    bool IsWorseAt(const EvaluationVector3 &position, const EvaluationSample &incumbent) const {
        const double distance = Distance(position, target_);
        return distance > incumbent.score && std::isfinite(distance);
    }

    EvaluationVector3 target_;
};

class PointEvaluator final : public IterationEvaluator {
public:
    explicit PointEvaluator(PointSettings settings) : settings_(settings) {}

    EvaluationPlan Plan(std::int64_t simulationHorizonMs,
                        std::int64_t earliestMutationTimeMs,
                        std::uint32_t tickDurationMs) const override {
        static_cast<void>(tickDurationMs);
        static_cast<void>(simulationHorizonMs);
        return {std::max(settings_.minimumTimeMs, earliestMutationTimeMs),
                settings_.maximumTimeMs};
    }
    bool ReadsDriveOnly() const override { return true; }

    std::unique_ptr<IterationEvaluationSession> CreateSession()
            const override {
        return std::make_unique<PointSession>(settings_.target);
    }
    bool IsBetter(const EvaluationSample &iteration,
                  const EvaluationSample &incumbent) const override {
        return iteration.score < incumbent.score;
    }

private:
    PointSettings settings_;
};

std::optional<PointSettings> ParseSettings(const OptionSettings &settings) {
    const auto minimum = ReadTimeSetting(settings, "minTimeMs");
    const auto maximum = ReadTimeSetting(settings, "maxTimeMs");
    const auto target = ReadVector3Settings(settings, "x", "y", "z");
    if (!minimum || !maximum || !target) return std::nullopt;
    return PointSettings{*minimum, *maximum, *target};
}

}  // namespace

OptionSettings DefaultPointTargetOptionSettings() {
    return {{"minTimeMs", "1000"},
            {"maxTimeMs", "6000"},
            {"x", "0"},
            {"y", "0"},
            {"z", "0"}};
}

std::optional<std::string> ValidatePointTargetOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto keyError = ValidateOptionSettingKeys(
                settings, DefaultPointTargetOptionSettings())) {
        return keyError;
    }
    const auto parsed = ParseSettings(settings);
    if (!parsed) return kUnreadableSetting;
    return ValidateTimeWindow(parsed->minimumTimeMs,
                              parsed->maximumTimeMs,
                              tickDurationMs,
                              "the minimum time",
                              true);
}

std::unique_ptr<IterationEvaluator> CreatePointTargetEvaluator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto error =
                ValidatePointTargetOptionSettings(settings, tickDurationMs)) {
        throw std::invalid_argument(*error);
    }
    return std::make_unique<PointEvaluator>(*ParseSettings(settings));
}

}  // namespace forevertas
