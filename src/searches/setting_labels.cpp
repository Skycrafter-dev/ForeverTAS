#include "searches/setting_labels.h"

#include "searches/algorithm_registry.h"
#include "searches/option_settings_utils.h"

#include <algorithm>
#include <map>
#include <utility>
#include <vector>

namespace forevertas {
namespace {

using Labels = std::vector<std::pair<std::string, std::string>>;

// Each component's settings, as its form labels them, in the form's order.
const std::map<std::string, Labels> &AllLabels() {
    static const std::map<std::string, Labels> labels{
            {kBasicBruteForceSearchId,
            {
             {"autoPromoteBest", "Build on each new best"},
             {"collectAttempts", "Attempts before building on the best (0 = at once)"}}},
            {kTreeSearchId,
            {
             {"segmentCount", "Segments"},
             {"leafCount", "Leaves per tree (0 = 2^segments)"},
             {"branchedSegmentCount", "Segments changed, up to"},
             {"varyBranchedSegmentCount", "Change a random number of segments up to that"},
             {"unbranchedSegments", "Other segments"},
             {"flatWorkerCount", "Basic bruteforce workers (multi-threaded CPU)"},
             {"autoPromoteBest", "Build on each new best"},
             {"collectAttempts", "Attempts before building on the best (0 = at once)"},
             {"branchedSegmentDistribution", "Segments changed: distribution"},
             {"itemKeepPercent", "Share of items kept (%)"},
             {"segmentChoice", "Segment choice"},
             {"migrationSeconds", "Share the best every (s, 0 = at once)"},
             {"repeatImprovedSegments", "Repeat improved segments"}}},
            {kAdaptiveEscalationSearchId,
            {
             {"segmentCount", "Segments"},
             {"escalateAfterTrees", "Trees without improvement before widening"},
             {"migrationSeconds", "Share the best every (s, 0 = at once)"},
             {"autoPromoteBest", "Build on each new best"},
             {"collectAttempts", "Attempts before building on the best (0 = at once)"}}},
            {kRandomSteeringModifierId,
            {
             {"minTimeMs", "Window start"},
             {"maxTimeMs", "Window end"},
             {"seed", "Seed"}}},
            {kExistingEventPerturbationModifierId,
            {
             {"minTimeMs", "Window start"},
             {"maxTimeMs", "Window end"},
             {"seed", "Seed"},
             {"minCount", "Changed per attempt (lowest)"},
             {"maxCount", "Changed per attempt (highest)"},
             {"maxTimeShiftMs", "Moved by up to"},
             {"steerMode", "Steering"},
             {"steerDeltaMin", "Change by (lowest)"},
             {"steerDeltaMax", "Change by (highest)"},
             {"steerAbsoluteMin", "Lowest steering value"},
             {"steerAbsoluteMax", "Highest steering value"},
             {"toggleAccelerate", "Also flips accelerate"},
             {"toggleBrake", "Also flips brake"}}},
            {kSmoothSteeringModifierId,
            {
             {"minTimeMs", "Window start"},
             {"maxTimeMs", "Window end"},
             {"seed", "Seed"},
             {"deformationCount", "Bends per attempt"},
             {"radiusMs", "Each reaches either side"},
             {"amplitudeMin", "Strength (lowest)"},
             {"amplitudeMax", "Strength (highest)"}}},
            {kInputInsertionModifierId,
            {
             {"minTimeMs", "Window start"},
             {"maxTimeMs", "Window end"},
             {"seed", "Seed"},
             {"steerEnabled", "Steering"},
             {"steerMode", "Steering value"},
             {"steerAbsoluteMin", "Steering lowest value"},
             {"steerAbsoluteMax", "Steering highest value"},
             {"steerOffsetMin", "Steering change by (lowest)"},
             {"steerOffsetMax", "Steering change by (highest)"},
             {"steerMinCount", "Steering added per attempt (lowest)"},
             {"steerMaxCount", "Steering added per attempt (highest)"},
             {"steerMinHoldMs", "Steering held at least"},
             {"steerMaxHoldMs", "Steering held up to"},
             {"accelerateEnabled", "Accelerate"},
             {"accelerateMinCount", "Accelerate added per attempt (lowest)"},
             {"accelerateMaxCount", "Accelerate added per attempt (highest)"},
             {"accelerateMaxHoldMs", "Accelerate held up to"},
             {"brakeEnabled", "Brake"},
             {"brakeMinCount", "Brake added per attempt (lowest)"},
             {"brakeMaxCount", "Brake added per attempt (highest)"},
             {"brakeMaxHoldMs", "Brake held up to"}}},
            {kInputDeletionModifierId,
            {
             {"minTimeMs", "Window start"},
             {"maxTimeMs", "Window end"},
             {"seed", "Seed"},
             {"steerEnabled", "Steering"},
             {"steerMaxCount", "Steering removed per attempt"},
             {"accelerateEnabled", "Accelerate"},
             {"accelerateMaxCount", "Accelerate removed per attempt"},
             {"brakeEnabled", "Brake"},
             {"brakeMaxCount", "Brake removed per attempt"}}},
            {kVelocityEvaluationId,
            {
             {"minTimeMs", "Window start"},
             {"maxTimeMs", "Window end"},
             {"mode", "Measure"},
             {"alignmentEnabled", "Only when heading that way"},
             {"directionX", "Direction X"},
             {"directionY", "Direction Y"},
             {"directionZ", "Direction Z"},
             {"minAlignmentPercent", "How closely (%)"},
             {"holdTicks", "Speed must hold for (ticks)"},
             {"holdDropPercent", "Allowed drop (%)"},
             {"directionMode", "Direction"},
             {"x", "X"},
             {"y", "Y"},
             {"z", "Z"}}},
            {kStuntPointsEvaluationId,
            {
             {"targetTimeMs", "Target time"}}},
            {kPreciseFinishTimeEvaluationId,
            {
}},
            {kVolumeEntryEvaluationId,
            {
             {"centerX", "Center X"},
             {"centerY", "Center Y"},
             {"centerZ", "Center Z"},
             {"sizeX", "Size X"},
             {"sizeY", "Size Y"},
             {"sizeZ", "Size Z"},
             {"yawDegrees", "Yaw"},
             {"pitchDegrees", "Pitch"},
             {"rollDegrees", "Roll"},
             {"measure", "Measure"}}},
            {kCustomVolumeEntryEvaluationId,
            {
             {"plane", "Plane"},
             {"originX", "Origin X"},
             {"originY", "Origin Y"},
             {"originZ", "Origin Z"},
             {"depth", "Depth"},
             {"polygon", "Outline"},
             {"measure", "Measure"}}},
            {kGateEntryEvaluationId,
            {
             {"gates", "Gates"},
             {"soft", "Rank misses by how close they came"},
             {"yawWeight", "Miss penalty per degree (m)"},
             {"speedWeight", "Miss penalty per km/h (m)"}}},
            {kPointTargetEvaluationId,
            {
             {"minTimeMs", "Window start"},
             {"maxTimeMs", "Window end"},
             {"x", "X"},
             {"y", "Y"},
             {"z", "Z"}}},
            {kPoseTargetEvaluationId,
            {
             {"minTimeMs", "Window start"},
             {"maxTimeMs", "Window end"},
             {"x", "X"},
             {"y", "Y"},
             {"z", "Z"},
             {"yawDegrees", "Yaw"},
             {"pitchDegrees", "Pitch"},
             {"rollDegrees", "Roll"},
             {"rotationWeightPercent", "Rotation weight (%)"},
             {"weightX", "Weight X"},
             {"weightY", "Weight Y"},
             {"weightZ", "Weight Z"},
             {"weightYaw", "Weight yaw"},
             {"weightPitch", "Weight pitch"},
             {"weightRoll", "Weight roll"},
             {"secondaryEnabled", "New goal within tolerance"},
             {"secondaryMode", "Secondary goal"},
             {"poseTolerance", "Weighted pose tolerance"}}},
            {kScriptedTargetEvaluationId,
            {
             {"minTimeMs", "Window start"},
             {"maxTimeMs", "Window end"},
             {"script", "Script"}}},
            {kDistanceTargetEvaluationId,
            {
             {"minTimeMs", "Window start"},
             {"maxTimeMs", "Window end"},
             {"eventType", "Reach"},
             {"checkpointIndex", "Checkpoint number"},
             {"lap", "Lap"},
             {"checkpointSlot", "Map slot"},
             {"eventIndex", "Passage number"},
             {"route", "Route"},
             {"reach", "Reach"}}},
            {kCheckpointTimeEvaluationId,
            {
             {"eventType", "Reach"},
             {"checkpointIndex", "Checkpoint number"},
             {"lap", "Lap"},
             {"checkpointSlot", "Map slot"},
             {"eventIndex", "Passage number"}}},
            {kTimeEvaluationId,
            {
             {"minTimeMs", "Window start"},
             {"maxTimeMs", "Window end"},
             {"goal", "Goal"}}}};
    return labels;
}

bool IsWholeNumber(const std::string &text) {
    return !text.empty() && text.find_first_not_of("0123456789") == std::string::npos;
}

// What a setting takes, judged by its default value.
std::string Expected(const std::string &defaultValue) {
    if (defaultValue == "true" || defaultValue == "false") return "on or off";
    if (IsWholeNumber(defaultValue)) return "a whole number, 0 or more";
    if (defaultValue.size() > 1 && defaultValue[0] == '-' && IsWholeNumber(defaultValue.substr(1)))
        return "a whole number";
    if (ParseFiniteDouble(defaultValue)) return "a number";
    return "";
}

}  // namespace

std::string SettingLabel(const std::string &componentId, const std::string &key) {
    const auto component = AllLabels().find(componentId);
    if (component == AllLabels().end()) return {};
    for (const auto &[name, label] : component->second)
        if (name == key) return label;
    return {};
}

std::string ExplainSettingsProblem(
        const std::string &componentId,
        const OptionSettings &settings,
        const OptionSettings &defaults,
        const std::string &problem,
        const std::function<std::optional<std::string>(const OptionSettings &)> &validate) {
    if (problem != kUnreadableSetting) return problem;
    // the form's order first, then any other setting
    std::vector<std::string> keys;
    if (const auto component = AllLabels().find(componentId); component != AllLabels().end())
        for (const auto &[key, label] : component->second) keys.push_back(key);
    for (const auto &[key, value] : settings)
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
    for (const std::string &key : keys) {
        const auto value = settings.find(key);
        const auto fallback = defaults.find(key);
        if (value == settings.end() || fallback == defaults.end() || value->second == fallback->second) continue;
        OptionSettings repaired = settings;
        repaired[key] = fallback->second;
        const auto after = validate(repaired);
        if (after && *after == problem) continue;
        std::string label = SettingLabel(componentId, key);
        if (label.empty()) label = key;
        std::string text = "\"" + label + "\" can't be \"" + value->second + "\"";
        if (value->second.empty()) text = "\"" + label + "\" is empty";
        const std::string expected = Expected(fallback->second);
        return expected.empty() ? text : text + ": it takes " + expected;
    }
    return "a setting could not be read";
}

}  // namespace forevertas
