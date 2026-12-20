#include "searches/algorithm_registry.h"

#include "input_timeline_time.h"
#include "evaluators/precise_finish_time_evaluator.h"
#include "evaluators/checkpoint_time_evaluator.h"
#include "evaluators/distance_target_evaluator.h"
#include "evaluators/time_evaluator.h"
#include "evaluators/custom_volume_entry_evaluator.h"
#include "evaluators/gate_entry_evaluator.h"
#include "evaluators/point_target_evaluator.h"
#include "evaluators/pose_target_evaluator.h"
#include "evaluators/scripted_target_evaluator.h"
#include "evaluators/stunt_points_evaluator.h"
#include "evaluators/velocity_evaluator.h"
#include "evaluators/volume_entry_evaluator.h"
#include "mutations/existing_event_perturbation_mutator.h"
#include "mutations/input_deletion_mutator.h"
#include "mutations/input_insertion_mutator.h"
#include "mutations/random_steering_mutator.h"
#include "mutations/smooth_steering_mutator.h"
#include "searches/basic_brute_force_search.h"
#include "searches/tree_search.h"
#include "searches/option_settings_utils.h"

#include <algorithm>
#include <stdexcept>

namespace forevertas {
namespace {

using SettingsValidator = std::optional<std::string> (*)(
        const OptionSettings &, std::uint32_t);

enum class SettingsEffect {
    SearchPolicy,
    Input,
    Evaluation
};

template<typename Product>
using SettingsFactory = std::unique_ptr<Product> (*)(
        const OptionSettings &, std::uint32_t);

std::optional<OptionSettings> PrepareConfiguredSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs,
        SettingsEffect effect) {
    if (effect != SettingsEffect::Input) return settings;
    return SimulationInputSettingsFromUserTimeline(settings, tickDurationMs);
}

std::optional<std::string> ValidateConfiguredSettings(
        const OptionSettings &userSettings,
        std::uint32_t tickDurationMs,
        SettingsEffect effect,
        SettingsValidator validateSimulationSettings) {
    if (tickDurationMs == 0u) {
        return "the tick length is 0";
    }
    const std::optional<OptionSettings> simulationSettings =
            PrepareConfiguredSettings(userSettings, tickDurationMs, effect);
    if (!simulationSettings) {
        return "timeline time is too large";
    }
    return validateSimulationSettings(*simulationSettings, tickDurationMs);
}

template<typename Product>
std::unique_ptr<Product> CreateConfiguredComponent(
        const OptionSettings &userSettings,
        std::uint32_t tickDurationMs,
        SettingsEffect effect,
        SettingsValidator validateSimulationSettings,
        SettingsFactory<Product> createFromSimulationSettings) {
    if (tickDurationMs == 0u) {
        throw std::invalid_argument(
                "tick duration must be greater than zero");
    }
    const std::optional<OptionSettings> simulationSettings =
            PrepareConfiguredSettings(userSettings, tickDurationMs, effect);
    if (!simulationSettings) {
        throw std::invalid_argument("timeline time is too large");
    }
    if (const auto error = validateSimulationSettings(
                *simulationSettings, tickDurationMs)) {
        throw std::invalid_argument(*error);
    }
    return createFromSimulationSettings(
            *simulationSettings, tickDurationMs);
}

template<typename Registration>
const Registration *FindRegistration(
        const std::vector<Registration> &registrations,
        const std::string &id) {
    const auto found = std::find_if(
            registrations.begin(),
            registrations.end(),
            [&id](const Registration &registration) {
                return registration.id == id ||
                        std::find(registration.legacyIds.begin(),
                                  registration.legacyIds.end(),
                                  id) != registration.legacyIds.end();
            });
    return found == registrations.end() ? nullptr : &*found;
}

}  // namespace

std::optional<std::string> SearchAlgorithmRegistration::validateSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) const {
    return ValidateConfiguredSettings(
            settings,
            tickDurationMs,
            SettingsEffect::SearchPolicy,
            validateSimulationSettings);
}

std::unique_ptr<SearchAlgorithm> SearchAlgorithmRegistration::create(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) const {
    return CreateConfiguredComponent<SearchAlgorithm>(
            settings,
            tickDurationMs,
            SettingsEffect::SearchPolicy,
            validateSimulationSettings,
            createFromSimulationSettings);
}

std::optional<std::string> ModifierRegistration::validateSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) const {
    return ValidateConfiguredSettings(
            settings,
            tickDurationMs,
            SettingsEffect::Input,
            validateSimulationSettings);
}

std::unique_ptr<InputMutator> ModifierRegistration::create(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) const {
    return CreateConfiguredComponent<InputMutator>(
            settings,
            tickDurationMs,
            SettingsEffect::Input,
            validateSimulationSettings,
            createFromSimulationSettings);
}

std::optional<std::string> EvaluationTargetRegistration::validateSettings(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) const {
    return ValidateConfiguredSettings(
            settings,
            tickDurationMs,
            SettingsEffect::Evaluation,
            validateSimulationSettings);
}

std::unique_ptr<IterationEvaluator> EvaluationTargetRegistration::create(
        const OptionSettings &settings,
        std::uint32_t tickDurationMs) const {
    return CreateConfiguredComponent<IterationEvaluator>(
            settings,
            tickDurationMs,
            SettingsEffect::Evaluation,
            validateSimulationSettings,
            createFromSimulationSettings);
}

const std::vector<SearchAlgorithmRegistration> &SearchAlgorithmRegistry() {
    static const std::vector<SearchAlgorithmRegistration> registrations{
            {kBasicBruteForceSearchId,
             {std::string("seri" "al-brute-force")},
             "Basic bruteforce",
             "BasicBruteForceSearchSettings.qml",
             DefaultBasicBruteForceOptionSettings(),
             {},
             &ValidateBasicBruteForceOptionSettings,
             &CreateBasicBruteForceSearch,
             true,
             true},
            {kTreeSearchId,
             {},
             "Tree search",
             "TreeSearchSettings.qml",
             DefaultTreeSearchOptionSettings(),
             {},
             &ValidateTreeSearchOptionSettings,
             &CreateTreeSearch,
             true,
             true},
            {kAdaptiveEscalationSearchId,
             {},
             "Adaptive escalation",
             "AdaptiveEscalationSearchSettings.qml",
             DefaultAdaptiveEscalationOptionSettings(),
             {},
             &ValidateAdaptiveEscalationOptionSettings,
             &CreateAdaptiveEscalationSearch,
             true,
             true}};
    return registrations;
}

std::optional<bool> ModifierRegistration::accesses(const OptionSettings &settings, ModifierChannel channel,
                                                    ModifierAccess access) const {
    if (accessRules.empty()) return std::nullopt;
    bool matches = false;
    for (const auto &rule : accessRules) {
        if (rule.channel != channel) continue;
        bool active = true;
        if (rule.enabledKey) {
            const auto entry = settings.find(rule.enabledKey);
            if (entry == settings.end()) return std::nullopt;
            const auto flag = ParseBoolean(entry->second);
            if (!flag) return std::nullopt;
            active = *flag;
        }
        if (rule.maximumKey) {
            const auto entry = settings.find(rule.maximumKey);
            if (entry == settings.end()) return std::nullopt;
            const auto count = ParseUnsignedDecimal32(entry->second);
            if (!count) return std::nullopt;
            if (rule.minimumKey) {
                const auto lower = settings.find(rule.minimumKey);
                if (lower == settings.end()) return std::nullopt;
                const auto minimum = ParseUnsignedDecimal32(lower->second);
                if (!minimum || *minimum > *count) return std::nullopt;
            }
            active = active && *count > 0;
        }
        if (active && (access == ModifierAccess::Writes ? rule.writes : rule.reads)) matches = true;
    }
    return matches;
}

const std::vector<ModifierRegistration> &ModifierRegistry() {
    using C = ModifierChannel;
    static const std::vector<ModifierRegistration> registrations{
            {kRandomSteeringModifierId,
             {},
             "Random steering",
             "RandomSteeringMutationSettings.qml",
             DefaultRandomSteeringOptionSettings(),
             {{"minTimeMs", "search/minMutateMs"},
              {"maxTimeMs", "search/maxMutateMs"},
              {"seed", "search/mutationSeed"}},
             &ValidateRandomSteeringOptionSettings,
             &CreateRandomSteeringMutator,
             {{C::Steering}}},
            {kExistingEventPerturbationModifierId,
             {},
             "Input changes",
             "ExistingEventPerturbationSettings.qml",
             DefaultExistingEventPerturbationSettings(),
             {},
             &ValidateExistingEventPerturbationSettings,
             &CreateExistingEventPerturbationMutator,
             {{C::Steering, nullptr, "maxCount", "minCount"},
              {C::Accelerate, "toggleAccelerate", "maxCount", "minCount"},
              {C::Gas, "toggleAccelerate", "maxCount", "minCount"},
              {C::Brake, "toggleBrake", "maxCount", "minCount"}}},
            {kSmoothSteeringModifierId,
             {},
             "Smooth steering",
             "SmoothSteeringSettings.qml",
             DefaultSmoothSteeringSettings(),
             {},
             &ValidateSmoothSteeringSettings,
             &CreateSmoothSteeringMutator,
             {{C::Steering, nullptr, "deformationCount"}}},
            {kInputInsertionModifierId,
             {},
             "Added inputs",
             "InputInsertionSettings.qml",
             DefaultInputInsertionSettings(),
             {},
             &ValidateInputInsertionSettings,
             &CreateInputInsertionMutator,
             {{C::Steering, "steerEnabled", "steerMaxCount", "steerMinCount"},
              {C::Accelerate, "accelerateEnabled", "accelerateMaxCount", "accelerateMinCount"},
              {C::Brake, "brakeEnabled", "brakeMaxCount", "brakeMinCount"}}},
            {kInputDeletionModifierId,
             {},
             "Removed inputs",
             "InputDeletionSettings.qml",
             DefaultInputDeletionSettings(),
             {},
             &ValidateInputDeletionSettings,
             &CreateInputDeletionMutator,
             {{C::Steering, "steerEnabled", "steerMaxCount"},
              {C::Accelerate, "accelerateEnabled", "accelerateMaxCount"},
              {C::Gas, "accelerateEnabled", "accelerateMaxCount"},
              {C::Brake, "brakeEnabled", "brakeMaxCount"}}}};
    return registrations;
}

const std::vector<EvaluationTargetRegistration> &EvaluationTargetRegistry() {
    static const std::vector<EvaluationTargetRegistration> registrations{
            {kVelocityEvaluationId,
             {"maximum-speed"},
             "Speed",
             "VelocityEvaluationSettings.qml",
             DefaultVelocityOptionSettings(),
             {},
             &ValidateVelocityOptionSettings,
             &CreateVelocityEvaluator},
            {kStuntPointsEvaluationId,
             {},
             "Stunt points",
             "StuntPointsEvaluationSettings.qml",
             DefaultStuntPointsOptionSettings(),
             {},
             &ValidateStuntPointsOptionSettings,
             &CreateStuntPointsEvaluator},
            {kPreciseFinishTimeEvaluationId,
             {"finish-time"},
             "Finish time",
             "PreciseFinishTimeEvaluationSettings.qml",
             DefaultPreciseFinishTimeOptionSettings(),
             {},
             &ValidatePreciseFinishTimeOptionSettings,
             &CreatePreciseFinishTimeEvaluator},
            {kVolumeEntryEvaluationId,
             {},
             "Box or shape",
             "VolumeEntryEvaluationSettings.qml",
             DefaultVolumeEntryOptionSettings(),
             {},
             &ValidateVolumeEntryOptionSettings,
             &CreateVolumeEntryEvaluator},
            {kCustomVolumeEntryEvaluationId,
             {},
             "Box or shape",
             "VolumeEntryEvaluationSettings.qml",
             DefaultCustomVolumeEntryOptionSettings(),
             {},
             &ValidateCustomVolumeEntryOptionSettings,
             &CreateCustomVolumeEntryEvaluator},
            {kGateEntryEvaluationId,
             {},
             "Gates",
             "GateEntryEvaluationSettings.qml",
             DefaultGateEntryOptionSettings(),
             {},
             &ValidateGateEntryOptionSettings,
             &CreateGateEntryEvaluator},
            {kPointTargetEvaluationId,
             {},
             "Point",
             "PointTargetEvaluationSettings.qml",
             DefaultPointTargetOptionSettings(),
             {},
             &ValidatePointTargetOptionSettings,
             &CreatePointTargetEvaluator},
            {kPoseTargetEvaluationId,
             {},
             "Car pose",
             "PoseTargetEvaluationSettings.qml",
             DefaultPoseTargetOptionSettings(),
             {},
             &ValidatePoseTargetOptionSettings,
             &CreatePoseTargetEvaluator},
            {kScriptedTargetEvaluationId,
             {},
             "Custom",
             "ScriptedTargetEvaluationSettings.qml",
             DefaultScriptedTargetOptionSettings(),
             {},
             &ValidateScriptedTargetOptionSettings,
             &CreateScriptedTargetEvaluator},
            {kDistanceTargetEvaluationId,
             {},
             "Distance",
             "DistanceTargetEvaluationSettings.qml",
             DefaultDistanceTargetOptionSettings(),
             {},
             &ValidateDistanceTargetOptionSettings,
             &CreateDistanceTargetEvaluator},
            {kCheckpointTimeEvaluationId,
             {},
             "Checkpoint time",
             "CheckpointTimeEvaluationSettings.qml",
             DefaultCheckpointTimeOptionSettings(),
             {},
             &ValidateCheckpointTimeOptionSettings,
             &CreateCheckpointTimeEvaluator},
            {kTimeEvaluationId,
             {},
             "Time",
             "TimeEvaluationSettings.qml",
             DefaultTimeOptionSettings(),
             {},
             &ValidateTimeOptionSettings,
             &CreateTimeEvaluator}};
    return registrations;
}

const SearchAlgorithmRegistration *FindSearchAlgorithm(
        const std::string &id) {
    return FindRegistration(SearchAlgorithmRegistry(), id);
}

const ModifierRegistration *FindModifier(
        const std::string &id) {
    return FindRegistration(ModifierRegistry(), id);
}

const EvaluationTargetRegistration *FindEvaluationTarget(
        const std::string &id) {
    return FindRegistration(EvaluationTargetRegistry(), id);
}

OptionConfiguration DefaultSearchAlgorithmConfiguration() {
    const SearchAlgorithmRegistration &registration =
            SearchAlgorithmRegistry().front();
    return {registration.id, registration.defaultSettings};
}

std::vector<OptionConfiguration> DefaultModifierConfigurations() {
    const ModifierRegistration &registration = ModifierRegistry().front();
    return {{registration.id, registration.defaultSettings}};
}

OptionConfiguration DefaultEvaluationTargetConfiguration() {
    const EvaluationTargetRegistration &registration =
            EvaluationTargetRegistry().front();
    return {registration.id, registration.defaultSettings};
}

}  // namespace forevertas
