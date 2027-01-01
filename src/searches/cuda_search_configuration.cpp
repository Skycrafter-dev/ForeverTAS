#include "searches/cuda_search_configuration.h"

#include "input_timeline_time.h"
#include "evaluators/box_axes.h"
#include "evaluators/custom_volume_entry_evaluator.h"
#include "evaluators/gate_entry_evaluator.h"
#include "evaluators/pose_target_evaluator.h"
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

// A turned box as the volume the kernel knows, turned: its outline in its own
// x and y from its center, as deep as its z.
PhysicsSandboxCudaCustomVolumeEntryEvaluator TurnedBoxVolume(const OptionSettings &settings, const BoxAngles &angles) {
    const BoxAxes axes = BoxAxesFromDegrees(angles.yaw, angles.pitch, angles.roll);
    const double halfX = Number(settings, "sizeX") * 0.5;
    const double halfY = Number(settings, "sizeY") * 0.5;
    const double halfZ = Number(settings, "sizeZ") * 0.5;
    PhysicsSandboxCudaCustomVolumeEntryEvaluator volume;
    volume.plane = PhysicsSandboxCudaCustomVolumeEntryEvaluator::Plane::XY;
    volume.origin = {Number(settings, "centerX") - halfZ * axes[2][0], Number(settings, "centerY") - halfZ * axes[2][1],
                     Number(settings, "centerZ") - halfZ * axes[2][2]};
    volume.depth = 2.0 * halfZ;
    volume.polygon = {{-halfX, -halfY, 0.0}, {halfX, -halfY, 0.0}, {halfX, halfY, 0.0}, {-halfX, halfY, 0.0}};
    volume.turned = true;
    for (std::size_t i = 0u; i < 3u; ++i) volume.axes[i] = {axes[i][0], axes[i][1], axes[i][2]};
    return volume;
}

}  // namespace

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
                            *ParseSteeringChange(
                                    settings.at("steerDeltaMin")),
                            *ParseSteeringChange(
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
                            *ParseSteeringChange(
                                    settings.at("amplitudeMin")),
                            *ParseSteeringChange(
                                    settings.at("amplitudeMax"))});
        } else if (configuration.id == kInputInsertionModifierId) {
            const auto minimumHold = settings.find("steerMinHoldMs");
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
                            *ParseSteeringChange(
                                    settings.at("steerOffsetMin")),
                            *ParseSteeringChange(
                                    settings.at("steerOffsetMax")),
                            minimumHold == settings.end()
                                    ? 0
                                    : *ParseSignedDecimal(minimumHold->second)});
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
        const bool alignmentEnabled = *ParseBoolean(settings.at("alignmentEnabled"));
        // Existing compute modules take the dot product for projected
        // scoring even with alignment off. Supply a cutoff below every
        // cosine in that case, without changing their descriptor ABI.
        const double minimumAlignment = alignmentEnabled
                ? Number(settings, "minAlignmentPercent") / 100.0 : -2.0;
        return PhysicsSandboxCudaVelocityEvaluator{
                settings.at("mode") == "projected",
                alignmentEnabled,
                {length <= 1e-12 ? 0.0 : x / length,
                 length <= 1e-12 ? 0.0 : y / length,
                 length <= 1e-12 ? 0.0 : z / length},
                minimumAlignment,
                towardsPoint,
                towardsPoint ? Vector(settings, "x", "y", "z")
                             : PhysicsSandboxCudaVector3{},
                static_cast<std::uint32_t>(std::stoul(setting("holdTicks", "1"))),
                settings.find("holdDropPercent") != settings.end() ? Number(settings, "holdDropPercent") / 100.0 : 0.0};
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
        const auto secondary = ReadPoseSecondaryOptions(settings);
        if (!secondary) throw std::invalid_argument("invalid pose secondary objective");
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
                  Number(settings, "weightRoll") / 100.0}},
                secondary->mode, secondary->tolerance};
    }
    if (configuration.id == kVolumeEntryEvaluationId) {
        const auto angles = ReadBoxAngles(settings);
        if (!angles) throw std::invalid_argument("the box's angles must be numbers");
        if (angles->turned()) {
            auto volume = TurnedBoxVolume(settings, *angles);
            volume.entrySpeed = setting("measure", "time") == "speed";
            return volume;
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
    if (configuration.id == kGateEntryEvaluationId) return BuildCudaGateEntryEvaluator(settings);
    if (configuration.id == kTimeEvaluationId) {
        return PhysicsSandboxCudaConditionTimeEvaluator{
                TimeEvaluatorMaximizes(settings)};
    }
    throw std::invalid_argument(
            "CUDA does not support evaluator: " + configuration.id);
}

}  // namespace forevertas
