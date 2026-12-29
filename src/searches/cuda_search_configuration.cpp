#include "searches/cuda_search_configuration.h"

#include "input_timeline_time.h"
#include "evaluators/box_axes.h"
#include "evaluators/custom_volume_entry_evaluator.h"
#include "evaluators/volume_entry_evaluator.h"
#include "searches/algorithm_registry.h"
#include "evaluators/scripted_target_evaluator.h"
#include "evaluators/time_evaluator.h"
#include "searches/option_settings_utils.h"

#include <array>
#include <cmath>
#include <stdexcept>
#include <string>
#include <utility>

namespace forevertas {
namespace {

using namespace forevervalidator::experimental;

const OptionSettings &SimulationInputSettings(
        const OptionConfiguration &configuration,
        std::uint32_t tickDurationMs,
        OptionSettings *storage) {
    const auto translated = SimulationInputSettingsFromUserTimeline(
            configuration.settings, tickDurationMs);
    if (!translated) {
        throw std::invalid_argument(
                "CUDA configuration timeline translation failed");
    }
    *storage = *translated;
    return *storage;
}

PhysicsSandboxCudaModifierWindow Window(const OptionSettings &settings) {
    return {*ParseSignedDecimal(settings.at("minTimeMs")),
            *ParseSignedDecimal(settings.at("maxTimeMs")),
            *ParseUnsignedDecimal32(settings.at("seed"))};
}

PhysicsSandboxCudaInsertionChannel InsertionChannel(
        const OptionSettings &settings,
        const char *enabled,
        const char *minimum,
        const char *maximum,
        const char *hold) {
    return {*ParseBoolean(settings.at(enabled)),
            *ParseUnsignedDecimal32(settings.at(minimum)),
            *ParseUnsignedDecimal32(settings.at(maximum)),
            *ParseSignedDecimal(settings.at(hold))};
}

PhysicsSandboxCudaDeletionChannel DeletionChannel(
        const OptionSettings &settings,
        const char *enabled,
        const char *maximum) {
    return {*ParseBoolean(settings.at(enabled)),
            *ParseUnsignedDecimal32(settings.at(maximum))};
}

double Number(const OptionSettings &settings, const char *key) {
    return *ParseFiniteDouble(settings.at(key));
}

PhysicsSandboxCudaVector3 Vector(const OptionSettings &settings,
                                 const char *x,
                                 const char *y,
                                 const char *z) {
    return {Number(settings, x),
            Number(settings, y),
            Number(settings, z)};
}

// A turned box one of whose sides still runs along an axis of the map, as the
// prism the kernel knows: its outline seen along that axis, that deep.
std::optional<PhysicsSandboxCudaCustomVolumeEntryEvaluator> TurnedBoxPrism(
        const OptionSettings &settings, const BoxAngles &angles) {
    const BoxAxes axes = BoxAxesFromDegrees(angles.yaw, angles.pitch, angles.roll);
    const std::array<double, 3> center{Number(settings, "centerX"), Number(settings, "centerY"),
                                       Number(settings, "centerZ")};
    const std::array<double, 3> half{Number(settings, "sizeX") * 0.5, Number(settings, "sizeY") * 0.5,
                                     Number(settings, "sizeZ") * 0.5};
    using Prism = PhysicsSandboxCudaCustomVolumeEntryEvaluator;
    for (std::size_t side = 0u; side < 3u; ++side) {
        for (std::size_t along = 0u; along < 3u; ++along) {
            const std::size_t u = along == 0u ? 1u : 0u;
            const std::size_t v = along == 2u ? 1u : 2u;
            if (std::abs(axes[side][u]) > 1e-12 || std::abs(axes[side][v]) > 1e-12) continue;
            Prism prism;
            prism.plane = along == 0u ? Prism::Plane::YZ : along == 1u ? Prism::Plane::XZ : Prism::Plane::XY;
            std::array<double, 3> origin = center;
            origin[along] -= half[side];
            prism.origin = {origin[0], origin[1], origin[2]};
            prism.depth = 2.0 * half[side];
            const std::size_t a = (side + 1u) % 3u;
            const std::size_t b = (side + 2u) % 3u;
            for (const auto &[toA, toB] : {std::pair{-1.0, -1.0}, {1.0, -1.0}, {1.0, 1.0}, {-1.0, 1.0}}) {
                prism.polygon.push_back({toA * half[a] * axes[a][u] + toB * half[b] * axes[b][u],
                                         toA * half[a] * axes[a][v] + toB * half[b] * axes[b][v], 0.0});
            }
            return prism;
        }
    }
    return std::nullopt;
}

}  // namespace

bool BoxFitsGpu(const OptionSettings &settings) {
    const auto angles = ReadBoxAngles(settings);
    return angles && (!angles->turned() || TurnedBoxPrism(settings, *angles));
}

std::vector<PhysicsSandboxCudaModifier> BuildCudaModifiers(
        const std::vector<OptionConfiguration> &modifiers,
        std::uint32_t tickDurationMs) {
    std::vector<PhysicsSandboxCudaModifier> result;
    result.reserve(modifiers.size());
    for (const OptionConfiguration &configuration : modifiers) {
        OptionSettings storage;
        const OptionSettings &settings = SimulationInputSettings(
                configuration, tickDurationMs, &storage);
        if (configuration.id == kRandomSteeringModifierId) {
            result.emplace_back(
                    PhysicsSandboxCudaRandomSteeringModifier{
                            Window(settings)});
        } else if (configuration.id ==
                   kExistingEventPerturbationModifierId) {
            result.emplace_back(
                    PhysicsSandboxCudaExistingEventModifier{
                            Window(settings),
                            *ParseUnsignedDecimal32(
                                    settings.at("minCount")),
                            *ParseUnsignedDecimal32(
                                    settings.at("maxCount")),
                            *ParseSignedDecimal(
                                    settings.at("maxTimeShiftMs")),
                            settings.at("steerMode") == "absolute",
                            *ParseNormalizedAnalogInput(
                                    settings.at("steerDeltaMin")),
                            *ParseNormalizedAnalogInput(
                                    settings.at("steerDeltaMax")),
                            *ParseNormalizedAnalogInput(
                                    settings.at("steerAbsoluteMin")),
                            *ParseNormalizedAnalogInput(
                                    settings.at("steerAbsoluteMax")),
                            *ParseBoolean(
                                    settings.at("toggleAccelerate")),
                            *ParseBoolean(settings.at("toggleBrake"))});
        } else if (configuration.id == kSmoothSteeringModifierId) {
            result.emplace_back(
                    PhysicsSandboxCudaSmoothSteeringModifier{
                            Window(settings),
                            *ParseUnsignedDecimal32(
                                    settings.at("deformationCount")),
                            *ParseSignedDecimal(settings.at("radiusMs")),
                            *ParseNormalizedAnalogInput(
                                    settings.at("amplitudeMin")),
                            *ParseNormalizedAnalogInput(
                                    settings.at("amplitudeMax"))});
        } else if (configuration.id == kInputInsertionModifierId) {
            result.emplace_back(
                    PhysicsSandboxCudaInputInsertionModifier{
                            Window(settings),
                            InsertionChannel(
                                    settings,
                                    "steerEnabled",
                                    "steerMinCount",
                                    "steerMaxCount",
                                    "steerMaxHoldMs"),
                            InsertionChannel(
                                    settings,
                                    "accelerateEnabled",
                                    "accelerateMinCount",
                                    "accelerateMaxCount",
                                    "accelerateMaxHoldMs"),
                            InsertionChannel(
                                    settings,
                                    "brakeEnabled",
                                    "brakeMinCount",
                                    "brakeMaxCount",
                                    "brakeMaxHoldMs"),
                            settings.at("steerMode") == "offset",
                            *ParseNormalizedAnalogInput(
                                    settings.at("steerAbsoluteMin")),
                            *ParseNormalizedAnalogInput(
                                    settings.at("steerAbsoluteMax")),
                            *ParseNormalizedAnalogInput(
                                    settings.at("steerOffsetMin")),
                            *ParseNormalizedAnalogInput(
                                    settings.at("steerOffsetMax"))});
        } else if (configuration.id == kInputDeletionModifierId) {
            result.emplace_back(
                    PhysicsSandboxCudaInputDeletionModifier{
                            Window(settings),
                            DeletionChannel(
                                    settings,
                                    "steerEnabled",
                                    "steerMaxCount"),
                            DeletionChannel(
                                    settings,
                                    "accelerateEnabled",
                                    "accelerateMaxCount"),
                            DeletionChannel(
                                    settings,
                                    "brakeEnabled",
                                    "brakeMaxCount")});
        } else {
            throw std::invalid_argument(
                    "CUDA does not support modifier: " +
                    configuration.id);
        }
    }
    return result;
}

std::optional<PhysicsSandboxCudaEvaluator> BuildCudaEvaluator(
        const OptionConfiguration &configuration,
        std::uint32_t tickDurationMs) {
    if (tickDurationMs == 0u) {
        throw std::invalid_argument(
                "CUDA evaluator tick duration must be greater than zero");
    }
    const OptionSettings &settings = configuration.settings;
    const auto setting = [&settings](const char *key,
                                     const char *fallback) {
        const auto found = settings.find(key);
        return found == settings.end() ? std::string(fallback)
                                       : found->second;
    };
    if (configuration.id == kVelocityEvaluationId) {
        const double x = Number(settings, "directionX");
        const double y = Number(settings, "directionY");
        const double z = Number(settings, "directionZ");
        const double length = std::sqrt((x * x + y * y) + z * z);
        const bool towardsPoint = setting("directionMode", "fixed") == "point";
        return PhysicsSandboxCudaVelocityEvaluator{
                settings.at("mode") == "projected",
                *ParseBoolean(settings.at("alignmentEnabled")),
                {length <= 1e-12 ? 0.0 : x / length,
                 length <= 1e-12 ? 0.0 : y / length,
                 length <= 1e-12 ? 0.0 : z / length},
                Number(settings, "minAlignmentPercent") / 100.0,
                towardsPoint,
                towardsPoint ? Vector(settings, "x", "y", "z")
                             : PhysicsSandboxCudaVector3{}};
    }
    if (configuration.id == kPointTargetEvaluationId) {
        return PhysicsSandboxCudaPointEvaluator{
                Vector(settings, "x", "y", "z")};
    }
    if (configuration.id == kPoseTargetEvaluationId) {
        constexpr double degreesToRadians =
                3.14159265358979323846 / 180.0;
        const double pitch =
                Number(settings, "pitchDegrees") *
                degreesToRadians * 0.5;
        const double yaw =
                Number(settings, "yawDegrees") *
                degreesToRadians * 0.5;
        const double roll =
                Number(settings, "rollDegrees") *
                degreesToRadians * 0.5;
        const double cp = std::cos(pitch);
        const double sp = std::sin(pitch);
        const double cy = std::cos(yaw);
        const double sy = std::sin(yaw);
        const double cr = std::cos(roll);
        const double sr = std::sin(roll);
        return PhysicsSandboxCudaPoseEvaluator{
                Vector(settings, "x", "y", "z"),
                sp * cy * cr + cp * sy * sr,
                cp * sy * cr - sp * cy * sr,
                cp * cy * sr - sp * sy * cr,
                cp * cy * cr + sp * sy * sr,
                Number(settings, "rotationWeightPercent") / 100.0,
                {{Number(settings, "weightX") / 100.0,
                  Number(settings, "weightY") / 100.0,
                  Number(settings, "weightZ") / 100.0,
                  Number(settings, "weightYaw") / 100.0,
                  Number(settings, "weightPitch") / 100.0,
                  Number(settings, "weightRoll") / 100.0}}};
    }
    if (configuration.id == kVolumeEntryEvaluationId) {
        const auto angles = ReadBoxAngles(settings);
        if (!angles) throw std::invalid_argument("the box's angles must be numbers");
        if (angles->turned()) {
            auto prism = TurnedBoxPrism(settings, *angles);
            if (!prism) {
                throw std::invalid_argument(
                        "a box turned about more than one axis is scored on the CPU only");
            }
            prism->entrySpeed = setting("measure", "time") == "speed";
            return *prism;
        }
        const double centerX = Number(settings, "centerX");
        const double centerY = Number(settings, "centerY");
        const double centerZ = Number(settings, "centerZ");
        const double halfX = Number(settings, "sizeX") * 0.5;
        const double halfY = Number(settings, "sizeY") * 0.5;
        const double halfZ = Number(settings, "sizeZ") * 0.5;
        return PhysicsSandboxCudaVolumeEntryEvaluator{
                {centerX - halfX, centerY - halfY, centerZ - halfZ},
                {centerX + halfX, centerY + halfY, centerZ + halfZ},
                setting("measure", "time") == "speed"};
    }
    if (configuration.id == kCustomVolumeEntryEvaluationId) {
        auto volume = BuildCudaCustomVolumeEntryEvaluator(settings, tickDurationMs);
        volume.entrySpeed = setting("measure", "time") == "speed";
        return volume;
    }
    if (configuration.id == kDistanceTargetEvaluationId) {
        PhysicsSandboxCudaDistanceEvaluator distance;
        distance.finish = settings.at("eventType") == "finish";
        distance.checkpointIndex =
                *ParseUnsignedDecimal32(settings.at("checkpointIndex")) - 1u;
        distance.lap = *ParseUnsignedDecimal32(settings.at("lap"));
        if (settings.at("checkpointSlot") != "-1")
            distance.checkpointSlot = *ParseUnsignedDecimal32(settings.at("checkpointSlot"));
        distance.eventIndex = *ParseUnsignedDecimal64(settings.at("eventIndex"));
        return distance;
    }
    if (configuration.id == kPreciseFinishTimeEvaluationId ||
        configuration.id == "finish-time") {
        return PhysicsSandboxCudaFinishTimeEvaluator{};
    }
    if (configuration.id == kCheckpointTimeEvaluationId) {
        // The CUDA/HIP kernel reconstructs accepted events from the race
        // counters; the selectors mirror the CPU checkpoint-time evaluator.
        PhysicsSandboxCudaCheckpointEvaluator checkpoint;
        checkpoint.finish = settings.at("eventType") == "finish";
        checkpoint.checkpointIndex =
                *ParseUnsignedDecimal32(settings.at("checkpointIndex")) - 1u;
        checkpoint.lap = *ParseUnsignedDecimal32(settings.at("lap"));
        if (settings.at("checkpointSlot") != "-1")
            checkpoint.checkpointSlot = *ParseUnsignedDecimal32(settings.at("checkpointSlot"));
        checkpoint.eventIndex = *ParseUnsignedDecimal64(settings.at("eventIndex"));
        return checkpoint;
    }
    if (configuration.id == kStuntPointsEvaluationId) {
        return PhysicsSandboxCudaStuntPointsEvaluator{};
    }
    if (configuration.id == kScriptedTargetEvaluationId) {
        return BuildCudaScriptedTargetEvaluator(settings, tickDurationMs);
    }
    if (configuration.id == kTimeEvaluationId) {
        return PhysicsSandboxCudaConditionTimeEvaluator{
                TimeEvaluatorMaximizes(settings)};
    }
    throw std::invalid_argument(
            "CUDA does not support evaluator: " + configuration.id);
}

}  // namespace forevertas
