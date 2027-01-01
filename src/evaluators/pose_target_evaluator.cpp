#include "evaluators/pose_target_evaluator.h"

#include "evaluators/evaluator_utils.h"
#include "searches/option_settings_utils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <sstream>
#include <stdexcept>

#include <forevervalidator/experimental/search_angle.h>

namespace forevertas {
namespace {

namespace secondary = forevervalidator::experimental::pose_secondary;

struct Quaternion {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    double w = 1.0;
};

Quaternion FromEulerDegrees(double yaw, double pitch, double roll) {
    constexpr double degreesToRadians = 3.14159265358979323846 / 180.0;
    const double cp = std::cos(pitch * degreesToRadians * 0.5);
    const double sp = std::sin(pitch * degreesToRadians * 0.5);
    const double cy = std::cos(yaw * degreesToRadians * 0.5);
    const double sy = std::sin(yaw * degreesToRadians * 0.5);
    const double cr = std::cos(roll * degreesToRadians * 0.5);
    const double sr = std::sin(roll * degreesToRadians * 0.5);
    return {sp * cy * cr + cp * sy * sr,
            cp * sy * cr - sp * cy * sr,
            cp * cy * sr - sp * sy * cr,
            cp * cy * cr + sp * sy * sr};
}

// The rotation from the target orientation to the car's, as a rotation
// vector in the target's own axes: x is pitch, y is yaw, z is roll (the
// axes FromEulerDegrees turns about). Its length is the angle between them.
EvaluationVector3 RotationErrorVector(
        const Quaternion &target,
        const forevervalidator::experimental::PhysicsSandboxStateView
                &state) {
    const double cx = state.car.rotationX;
    const double cy = state.car.rotationY;
    const double cz = state.car.rotationZ;
    const double cw = state.car.rotationW;
    // conjugate(target) * car
    const double tx = -target.x;
    const double ty = -target.y;
    const double tz = -target.z;
    const double tw = target.w;
    double x = tw * cx + tx * cw + ty * cz - tz * cy;
    double y = tw * cy - tx * cz + ty * cw + tz * cx;
    double z = tw * cz + tx * cy - ty * cx + tz * cw;
    double w = tw * cw - tx * cx - ty * cy - tz * cz;
    if (w < 0.0) {
        x = -x;
        y = -y;
        z = -z;
        w = -w;
    }
    const double sine = std::sqrt(x * x + y * y + z * z);
    if (sine <= 1e-12) return {};
    const double angle = 2.0 * forevervalidator::experimental::SearchAtan2(sine, w);
    return {x / sine * angle, y / sine * angle, z / sine * angle};
}

struct PoseWeights {
    // World X, Y, Z; then yaw, pitch, roll. 1 counts an axis fully.
    EvaluationVector3 position{1.0, 1.0, 1.0};
    double yaw = 1.0;
    double pitch = 1.0;
    double roll = 1.0;
};

struct PoseSettings {
    std::int64_t minimumTimeMs = 0;
    std::int64_t maximumTimeMs = 0;
    EvaluationVector3 position;
    Quaternion orientation;
    double rotationWeight = 0.5;
    PoseWeights weights;
    PoseSecondaryOptions secondary;
};

// Distance and angle with each axis weighted; equal weights of 1 give the
// plain distance and angle.
double WeightedPositionError(const PoseSettings &settings,
                             const EvaluationVector3 &position) {
    const EvaluationVector3 d = Difference(position, settings.position);
    const EvaluationVector3 &w = settings.weights.position;
    return std::sqrt(w.x * d.x * d.x + w.y * d.y * d.y + w.z * d.z * d.z);
}

double WeightedRotationError(const PoseSettings &settings,
                             const EvaluationVector3 &rotation) {
    const PoseWeights &w = settings.weights;
    return std::sqrt(w.pitch * rotation.x * rotation.x +
                     w.yaw * rotation.y * rotation.y +
                     w.roll * rotation.z * rotation.z);
}

class PoseSession final : public IterationEvaluationSession {
public:
    std::unique_ptr<IterationEvaluationSession> Clone() const override {
        return std::make_unique<PoseSession>(*this);
    }

    explicit PoseSession(PoseSettings settings) : settings_(settings) {}

    std::optional<EvaluationSample> Observe(
            const std::optional<
                    forevervalidator::experimental::PhysicsSandboxStateView>
                    &previous,
            const forevervalidator::experimental::PhysicsSandboxStateView
                    &current) override {
        static_cast<void>(previous);
        const double positionError =
                WeightedPositionError(settings_, PositionOf(current));
        const double rotationError = WeightedRotationError(
                settings_,
                RotationErrorVector(settings_.orientation, current));
        const double poseError = (1.0 - settings_.rotationWeight) * positionError +
                settings_.rotationWeight * rotationError;
        const double time = static_cast<double>(current.timeMs);
        const auto mode = settings_.secondary.mode;
        double rank = poseError;
        if (secondary::Qualifies(mode, poseError, settings_.secondary.tolerance)) {
            const auto velocity = VelocityOf(current);
            rank = secondary::Rank(mode, secondary::Metric(
                    mode, time, {velocity.x, velocity.y, velocity.z}));
        }
        return EvaluationSample{rank, time, EvaluationDescription::Later(
                [rank, poseError, positionError, rotationError, time, mode] {
                    return DescribePoseEvaluation(rank, poseError, positionError, rotationError, time, mode);
                })};
    }

    // The position alone makes it worse; the angle takes far longer to work out.
    bool IsWorse(const forevervalidator::experimental::PhysicsSandboxStateView &current,
                 const EvaluationSample &incumbent) const override {
        return PlaceAloneTells() && IsPlaceWorse(PositionOf(current), incumbent) &&
               std::isfinite(current.car.rotationX + current.car.rotationY +
                             current.car.rotationZ + current.car.rotationW);
    }

    // (a rotation that is no number stays so, and the batch's last tick,
    // which is never counted here, tells of it)
    std::size_t WorseTicks(const forevervalidator::experimental::PhysicsSandboxTicks &ticks,
                           std::size_t first, std::size_t last,
                           const EvaluationSample &incumbent) const override {
        if (!PlaceAloneTells()) return 0u;
        return CountWorseTicks(ticks, first, last,
                               [&](const EvaluationVector3 &position, const EvaluationVector3 &) {
                                   return IsPlaceWorse(position, incumbent);
                               });
    }

private:
    bool PlaceAloneTells() const {
        const PoseWeights &w = settings_.weights;
        return settings_.secondary.mode == secondary::Mode::Off &&
               settings_.rotationWeight >= 0.0 && settings_.rotationWeight <= 1.0 &&
               w.yaw >= 0.0 && w.pitch >= 0.0 && w.roll >= 0.0;
    }
    bool IsPlaceWorse(const EvaluationVector3 &position, const EvaluationSample &incumbent) const {
        const double error = (1.0 - settings_.rotationWeight) *
                WeightedPositionError(settings_, position);
        return error > incumbent.score && std::isfinite(error);
    }

    PoseSettings settings_;
};

class PoseEvaluator final : public IterationEvaluator {
public:
    explicit PoseEvaluator(PoseSettings settings) : settings_(settings) {}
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
        return std::make_unique<PoseSession>(settings_);
    }
    bool IsBetter(const EvaluationSample &iteration,
                  const EvaluationSample &incumbent) const override {
        return iteration.score < incumbent.score;
    }

private:
    PoseSettings settings_;
};

std::optional<PoseSettings> ParseSettings(const OptionSettings &settings) {
    const auto minimum = ReadTimeSetting(settings, "minTimeMs");
    const auto maximum = ReadTimeSetting(settings, "maxTimeMs");
    const auto position = ReadVector3Settings(settings, "x", "y", "z");
    const auto yaw = ReadDoubleSetting(settings, "yawDegrees");
    const auto pitch = ReadDoubleSetting(settings, "pitchDegrees");
    const auto roll = ReadDoubleSetting(settings, "rollDegrees");
    const auto weight = ReadDoubleSetting(settings, "rotationWeightPercent");
    const auto extra = ReadPoseSecondaryOptions(settings);
    if (!minimum || !maximum || !position || !yaw || !pitch || !roll ||
        !weight || *weight < 0.0 || *weight > 100.0 || !extra) {
        return std::nullopt;
    }
    std::array<double, 6> axes{};
    constexpr const char *axisKeys[] = {"weightX", "weightY", "weightZ",
                                        "weightYaw", "weightPitch",
                                        "weightRoll"};
    for (std::size_t index = 0; index < axes.size(); ++index) {
        const auto value = ReadDoubleSetting(settings, axisKeys[index]);
        if (!value || *value < 0.0 || *value > 100.0) return std::nullopt;
        axes[index] = *value / 100.0;
    }
    return PoseSettings{*minimum,
                        *maximum,
                        *position,
                        FromEulerDegrees(*yaw, *pitch, *roll),
                        *weight / 100.0,
                        {{axes[0], axes[1], axes[2]},
                         axes[3],
                         axes[4],
                         axes[5]},
                        *extra};
}

}  // namespace

std::optional<PoseSecondaryOptions> ReadPoseSecondaryOptions(const OptionSettings &settings) {
    const auto setting = [&](const char *key, const char *fallback) {
        const auto found = settings.find(key);
        return found == settings.end() ? std::string(fallback) : found->second;
    };
    const auto enabled = ParseBoolean(setting("secondaryEnabled", "false"));
    if (!enabled) return std::nullopt;
    PoseSecondaryOptions options;
    if (!*enabled) return options;
    const auto mode = setting("secondaryMode", "speed");
    if (mode == "speed") options.mode = secondary::Mode::Speed;
    else if (mode == "time") options.mode = secondary::Mode::Time;
    else return std::nullopt;
    const auto tolerance = ParseFiniteDouble(setting("poseTolerance", "0.1"));
    if (!tolerance || *tolerance < 0.0) return std::nullopt;
    options.tolerance = *tolerance;
    return options;
}

std::optional<double> PoseErrorAt(
        const OptionSettings &settings,
        const forevervalidator::experimental::PhysicsSandboxStateView &state) {
    const auto pose = ParseSettings(settings);
    if (!pose) return std::nullopt;
    return (1.0 - pose->rotationWeight) * WeightedPositionError(*pose, PositionOf(state)) +
           pose->rotationWeight * WeightedRotationError(
                   *pose, RotationErrorVector(pose->orientation, state));
}

double PoseSecondaryMetricFromRank(secondary::Mode mode, double rank, double timeMs) {
    return mode == secondary::Mode::Time ? timeMs : -rank - 1.0;
}

std::string DescribePoseEvaluation(
        double rank, double poseError, double positionError, double rotationError, double timeMs,
        secondary::Mode mode) {
    std::ostringstream description;
    description.precision(8);
    if (mode != secondary::Mode::Off && rank < 0.0) {
        const double value = PoseSecondaryMetricFromRank(mode, rank, timeMs);
        if (mode == secondary::Mode::Time) {
            description << "Pose reached at " << FormatRaceTimeMilliseconds(timeMs);
        } else {
            description << "Speed in pose: " << value << " m/s";
        }
        description << "; ";
    }
    description << "Pose error: " << poseError
                << " (position " << positionError << " m, rotation "
                << rotationError * 180.0 / 3.14159265358979323846
                << " deg) at "
                << FormatRaceTimeMilliseconds(timeMs);
    return description.str();
}

OptionSettings DefaultPoseTargetOptionSettings() {
    return {{"minTimeMs", "1000"},
            {"maxTimeMs", "6000"},
            {"x", "0"},
            {"y", "0"},
            {"z", "0"},
            {"yawDegrees", "0"},
            {"pitchDegrees", "0"},
            {"rollDegrees", "0"},
            {"rotationWeightPercent", "50"},
            {"weightX", "100"},
            {"weightY", "100"},
            {"weightZ", "100"},
            {"weightYaw", "100"},
            {"weightPitch", "100"},
            {"weightRoll", "100"},
            {"secondaryEnabled", "false"},
            {"secondaryMode", "speed"},
            {"poseTolerance", "0.1"}};
}

std::optional<std::string> ValidatePoseTargetOptionSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    auto expected = DefaultPoseTargetOptionSettings();
    for (const char *key : {"secondaryEnabled", "secondaryMode", "poseTolerance"}) {
        if (settings.find(key) == settings.end()) expected.erase(key);
    }
    if (const auto keyError = ValidateOptionSettingKeys(settings, expected)) return keyError;
    if (!ReadPoseSecondaryOptions(settings))
        return "the secondary pose score needs a goal (speed or time) and a tolerance of at least 0";
    const auto parsed = ParseSettings(settings);
    if (!parsed) {
        return "positions and angles must be numbers, and weights between 0 and 100";
    }
    return ValidateTimeWindow(parsed->minimumTimeMs,
                              parsed->maximumTimeMs,
                              tickDurationMs,
                              "the minimum time",
                              true);
}

std::unique_ptr<IterationEvaluator> CreatePoseTargetEvaluator(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) {
    if (const auto error =
                ValidatePoseTargetOptionSettings(settings, tickDurationMs)) {
        throw std::invalid_argument(*error);
    }
    return std::make_unique<PoseEvaluator>(*ParseSettings(settings));
}

}  // namespace forevertas
