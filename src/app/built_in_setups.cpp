#include "app/built_in_setups.h"

#include "searches/algorithm_registry.h"

namespace forevertas::app {
namespace {

OptionConfiguration Search(bool improveBase) {
    return {kBasicBruteForceSearchId, {{"autoPromoteBest", improveBase ? "true" : "false"}, {"collectAttempts", "0"}}};
}

std::vector<BuiltInSetup> Make() {
    std::vector<BuiltInSetup> setups;
    {
        // the start: steering inserted (one input at a time), moved and
        // deleted in the first 2 seconds, gas kept as it is, judged on the
        // speed at 2.1 s
        BuiltInSetup setup{"start-trick", "Start trick",
                           "The most speed at 2.1 s from steering inserted, changed and deleted in the first 2 "
                           "seconds. Any map.",
                           {}};
        setup.settings.search = Search(true);
        const std::pair<std::string, std::string> window[] = {{"minTimeMs", "0"}, {"maxTimeMs", "2000"}};
        const auto pass = [&](const char *id, std::initializer_list<std::pair<const std::string, std::string>> more) {
            OptionSettings settings(more);
            settings.insert(std::begin(window), std::end(window));
            return share::SharePass{{id, std::move(settings)}, true, std::nullopt};
        };
        setup.settings.passes = std::vector<share::SharePass>{
                pass(kInputInsertionModifierId, {{"steerEnabled", "true"}, {"steerMaxHoldMs", "0"},
                                                 {"accelerateEnabled", "false"}, {"brakeEnabled", "false"}}),
                pass(kExistingEventPerturbationModifierId, {{"toggleAccelerate", "false"}, {"toggleBrake", "false"}}),
                pass(kInputDeletionModifierId, {{"steerEnabled", "true"}, {"accelerateEnabled", "false"},
                                                {"brakeEnabled", "false"}})};
        setup.settings.target = OptionConfiguration{
                kVelocityEvaluationId, {{"minTimeMs", "2100"}, {"maxTimeMs", "2100"}, {"mode", "total"},
                                        {"alignmentEnabled", "false"}}};
        setup.settings.conditionScript = "";
        setup.settings.simulationHorizonMs = 2100u;
        setups.push_back(std::move(setup));
    }
    {
        BuiltInSetup setup{"finish-time", "Finish time",
                           "The earliest finish; each better run becomes the base. Keeps your passes.", {}};
        setup.settings.search = Search(true);
        setup.settings.target = OptionConfiguration{kPreciseFinishTimeEvaluationId, {}};
        setups.push_back(std::move(setup));
    }
    {
        BuiltInSetup setup{"speed-box", "Speed into a box",
                           "The fastest entry into your box (the trigger). Place the box first.", {}};
        setup.settings.search = Search(true);
        setup.settings.target = OptionConfiguration{kVolumeEntryEvaluationId, {{"measure", "speed"}}};
        setups.push_back(std::move(setup));
    }
    {
        BuiltInSetup setup{"checkpoint-distance", "Distance to a checkpoint",
                           "The car closest to your checkpoint, measured around walls. Pick the checkpoint and the "
                           "window first.",
                           {}};
        setup.settings.search = Search(true);
        setup.settings.target = OptionConfiguration{kDistanceTargetEvaluationId,
                                                    {{"eventType", "checkpoint"}, {"route", "around"}}};
        setups.push_back(std::move(setup));
    }
    {
        BuiltInSetup setup{"uberbug", "Uberbug",
                           "Aims the car at your point with base improvement off, so the search keeps your setup. "
                           "Place the point first.",
                           {}};
        setup.settings.search = Search(false);
        setup.settings.target = OptionConfiguration{kPointTargetEvaluationId, {}};
        setups.push_back(std::move(setup));
    }
    {
        BuiltInSetup setup{"nose-down", "Nose down (nosebug)",
                           "The car's nose pointing down (pitch 85°), wherever it is and whichever way it faces. "
                           "Set the window first.",
                           {}};
        setup.settings.search = Search(false);
        setup.settings.target = OptionConfiguration{
                kPoseTargetEvaluationId, {{"pitchDegrees", "85"}, {"rollDegrees", "0"}, {"rotationWeightPercent", "100"},
                                          {"weightX", "0"}, {"weightY", "0"}, {"weightZ", "0"}, {"weightYaw", "0"},
                                          {"weightPitch", "100"}, {"weightRoll", "100"}}};
        setups.push_back(std::move(setup));
    }
    return setups;
}

}  // namespace

const std::vector<BuiltInSetup> &BuiltInSetups() {
    static const std::vector<BuiltInSetup> setups = Make();
    return setups;
}

}  // namespace forevertas::app
