#include "evaluators/velocity_evaluator.h"

#include "evaluators/evaluator_utils.h"
#include "searches/option_settings_utils.h"

#include <forevervalidator/experimental/velocity_hold.h>

#include <cmath>
#include <stdexcept>

namespace forevertas {
namespace {

struct VelocitySettings {
    std::int64_t minimumTimeMs = 0;
    std::int64_t maximumTimeMs = 0;
    bool projected = false;
    bool alignmentEnabled = false;
    EvaluationVector3 direction;
    double minimumAlignment = -1.0;
    // The direction is from the car towards this point, every tick.
    bool towardsPoint = false;
    EvaluationVector3 point;
    std::uint32_t holdTicks = 1u;
    double holdAllowedDrop = 0.0;
    std::uint32_t tickDurationMs = 10u;
};

class VelocitySession final : public IterationEvaluationSession {
public:
    std::unique_ptr<IterationEvaluationSession> Clone() const override {
        return std::make_unique<VelocitySession>(*this);
    }

    explicit VelocitySession(VelocitySettings settings)
        : settings_(settings) {}

    std::optional<EvaluationSample> Observe(
            const std::optional<
                    forevervalidator::experimental::PhysicsSandboxStateView>
                    &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &current) override {
        static_cast<void>(previous);
        const EvaluationVector3 velocity = VelocityOf(current);
        const double speed = Length(velocity);
        const EvaluationVector3 direction = DirectionAt(PositionOf(current));
        if (settings_.alignmentEnabled) {
            const double alignment = speed <= 1e-12
                    ? 0.0 : Dot(Normalize(velocity), direction);
            if (alignment < settings_.minimumAlignment) return std::nullopt;
        }
        double objective = settings_.projected ? Dot(velocity, direction) : speed;
        if (settings_.holdTicks > 1u &&
            !hold_.Observe(current.timeMs / settings_.tickDurationMs,
                           settings_.holdTicks, settings_.holdAllowedDrop, objective)) {
            return std::nullopt;
        }
        const char *label = settings_.holdTicks > 1u
                ? (settings_.projected ? "Sustained projected velocity" : "Sustained velocity")
                : (settings_.projected ? "Projected velocity" : "Velocity");
        const double timeMs = static_cast<double>(current.timeMs);
        return EvaluationSample{
                objective, timeMs,
                EvaluationDescription::Later([label, objective, timeMs] {
                    return MetricDescription(label, objective, "m/s", timeMs);
                })};
    }

    bool IsWorse(const forevervalidator::experimental::PhysicsSandboxStateView &current,
                 const EvaluationSample &incumbent) const override {
        return settings_.holdTicks <= 1u && IsWorseAt(PositionOf(current), VelocityOf(current), incumbent);
    }

    std::size_t WorseTicks(const forevervalidator::experimental::PhysicsSandboxTicks &ticks,
                           std::size_t first, std::size_t last,
                           const EvaluationSample &incumbent) const override {
        if (settings_.holdTicks > 1u) return 0u;
        return CountWorseTicks(ticks, first, last,
                               [&](const EvaluationVector3 &position, const EvaluationVector3 &velocity) {
                                   return IsWorseAt(position, velocity, incumbent);
                               });
    }

private:
    bool IsWorseAt(const EvaluationVector3 &position, const EvaluationVector3 &velocity,
                   const EvaluationSample &incumbent) const {
        const double objective = settings_.projected
                ? Dot(velocity, DirectionAt(position)) : Length(velocity);
        return objective < incumbent.score && std::isfinite(objective);
    }

    EvaluationVector3 DirectionAt(const EvaluationVector3 &position) const {
        return settings_.towardsPoint
                ? Normalize(Difference(settings_.point, position))
                : settings_.direction;
    }

    VelocitySettings settings_;
    forevervalidator::experimental::VelocityHold hold_;
};

class VelocityEvaluator final : public IterationEvaluator {
public:
    explicit VelocityEvaluator(VelocitySettings settings)
        : settings_(settings) {}

    bool CanReusePointwiseScore() const { return settings_.holdTicks <= 1u; }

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
        return std::make_unique<VelocitySession>(settings_);
    }

    bool IsBetter(const EvaluationSample &iteration,
                  const EvaluationSample &incumbent) const override {
        return iteration.score > incumbent.score;
    }

private:
    VelocitySettings settings_;
};

std::optional<VelocitySettings> ParseSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs,
        std::string *error) {
    const auto minimum = ReadTimeSetting(settings, "minTimeMs");
    const auto maximum = ReadTimeSetting(settings, "maxTimeMs");
    const auto direction = ReadVector3Settings(
            settings, "directionX", "directionY", "directionZ");
    const auto alignment = ReadDoubleSetting(settings, "minAlignmentPercent");
    const auto alignmentEnabled = ParseBoolean(settings.at("alignmentEnabled"));
    const std::string &mode = settings.at("mode");
    const std::string &directionMode = settings.at("directionMode");
    const auto point = ReadVector3Settings(settings, "x", "y", "z");
    if (!minimum || !maximum || !direction || !alignment ||
        !alignmentEnabled || !point ||
        (mode != "total" && mode != "projected") ||
        (directionMode != "fixed" && directionMode != "point")) {
        if (error) *error = kUnreadableSetting;
        return std::nullopt;
    }
    const bool projected = mode == "projected";
    const bool towardsPoint = directionMode == "point";
    const EvaluationVector3 normalized = Normalize(*direction);
    if (!towardsPoint && (projected || *alignmentEnabled) &&
        Length(normalized) <= 1e-12) {
        if (error) *error = "the direction can't be zero";
        return std::nullopt;
    }
    if (*alignment < -100.0 || *alignment > 100.0) {
        if (error) *error = "the minimum alignment must be between -100 and 100";
        return std::nullopt;
    }
    const auto ticks = ParseUnsignedDecimal64(
            settings.find("holdTicks") != settings.end() ? settings.at("holdTicks") : "1");
    const auto allowedDrop = settings.find("holdDropPercent") != settings.end()
            ? ReadDoubleSetting(settings, "holdDropPercent") : std::optional<double>{0.0};
    if (!ticks || *ticks < 1u ||
        *ticks > forevervalidator::experimental::kMaxVelocityHoldTicks) {
        if (error) *error = "speed must hold for 1 to 16 ticks";
        return std::nullopt;
    }
    if (!allowedDrop || !std::isfinite(*allowedDrop) || *allowedDrop < 0.0 || *allowedDrop > 100.0) {
        if (error) *error = "the allowed speed drop must be between 0 and 100 percent";
        return std::nullopt;
    }
    return VelocitySettings{*minimum,
                            *maximum,
                            projected,
                            *alignmentEnabled,
                            normalized,
                            *alignment / 100.0,
                            towardsPoint,
                            *point,
                            static_cast<std::uint32_t>(*ticks),
                            *allowedDrop / 100.0,
                            tickDurationMs};
}

}  // namespace

bool CanReuseVelocityScore(const IterationEvaluator &evaluator) {
    const auto *velocity = dynamic_cast<const VelocityEvaluator *>(&evaluator);
    return velocity != nullptr && velocity->CanReusePointwiseScore();
}

OptionSettings DefaultVelocityOptionSettings() {
    return {{"minTimeMs", "1000"},
            {"maxTimeMs", "6000"},
            {"mode", "total"},
            {"alignmentEnabled", "false"},
            {"directionX", "1"},
            {"directionY", "0"},
            {"directionZ", "0"},
            {"minAlignmentPercent", "-100"},
            {"directionMode", "fixed"},
            {"x", "0"},
            {"y", "0"},
            {"z", "0"},
            {"holdTicks", "1"},
            {"holdDropPercent", "0"}};
}

std::optional<std::string> ValidateVelocityOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    auto expected = DefaultVelocityOptionSettings();
    for (const char *optional : {"holdTicks", "holdDropPercent"}) {
        if (settings.find(optional) == settings.end()) expected.erase(optional);
    }
    if (const auto keyError = ValidateOptionSettingKeys(settings, expected)) {
        return keyError;
    }
    std::string parseError;
    const auto parsed = ParseSettings(settings, tickDurationMs, &parseError);
    if (!parsed) return parseError;
    return ValidateTimeWindow(parsed->minimumTimeMs,
                              parsed->maximumTimeMs,
                              tickDurationMs,
                              "the minimum time",
                              true);
}

std::unique_ptr<IterationEvaluator> CreateVelocityEvaluator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto error =
                ValidateVelocityOptionSettings(settings, tickDurationMs)) {
        throw std::invalid_argument(*error);
    }
    return std::make_unique<VelocityEvaluator>(*ParseSettings(settings, tickDurationMs, nullptr));
}

}  // namespace forevertas
