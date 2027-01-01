// Fixed-seed, real-replay cases for the native loopback test. Settings match
// the focused single-backend search fixtures; no mock score or physics.
#pragma once
#include "anti_trigger_search_cases.h"
#include "conditions/condition_program.h"
#include "evaluators/scripted_target_evaluator.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace room_parity {
using namespace forevertas;
inline void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
inline SearchRequest Steering(const char *packs, const char *replay) {
    SearchRequest request{packs, replay};
    request.simulationHorizonMs = 1550;
    request.baseInputCommands = ParseInputScript("0.00 press up").commands;
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    const auto *const evaluator = FindEvaluationTarget(kScriptedTargetEvaluationId);
    if (!insertion || !evaluator) throw std::runtime_error("missing test algorithms");

    request.modifiers = {{insertion->id, insertion->defaultSettings}};
    auto &pass = request.modifiers.front().settings;
    pass["seed"] = "8413";
    pass["minTimeMs"] = "100";
    pass["maxTimeMs"] = "450";
    pass["steerMode"] = "absolute";
    pass["steerMinCount"] = pass["steerMaxCount"] = "1";
    pass["steerMinHoldMs"] = "90";
    pass["steerMaxHoldMs"] = "130";

    request.evaluationTarget = {evaluator->id, evaluator->defaultSettings};
    auto &target = request.evaluationTarget.settings;
    target["minTimeMs"] = target["maxTimeMs"] = "1500";
    target["script"] = "max abs(car.yaw - 1.57079632679)";

    return request;
}
inline SearchRequest Last(const char *packs, const char *replay) {
    SearchRequest request{packs, replay};
    request.backend = PhysicsBackend::OptimizedCpu;
    request.simulationHorizonMs = 1700u;
    request.baseInputCommands = ParseInputScript("0.90 press up").commands;
    const auto *const strategy = FindSearchAlgorithm(kBasicBruteForceSearchId);
    const auto *const pass = FindModifier(kInputInsertionModifierId);
    const auto *const target = FindEvaluationTarget(kVelocityEvaluationId);
    Check(strategy && pass && target, "missing algorithms in the last-improvement fixture");
    request.searchAlgorithm = {strategy->id, strategy->defaultSettings};
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    request.modifiers = {{pass->id, pass->defaultSettings}};
    auto &modifier = request.modifiers.front().settings;
    modifier["seed"] = "1179926867";  // same seed as the native Last Improvement fixture
    modifier["minTimeMs"] = "10";
    modifier["maxTimeMs"] = "890";
    modifier["steerEnabled"] = "false";
    modifier["brakeEnabled"] = "false";
    modifier["accelerateEnabled"] = "true";
    modifier["accelerateMinCount"] = modifier["accelerateMaxCount"] = "1";
    modifier["accelerateMaxHoldMs"] = "800";
    request.evaluationTarget = {target->id, target->defaultSettings};
    auto &settings = request.evaluationTarget.settings;
    settings["minTimeMs"] = "1200";
    settings["maxTimeMs"] = "1200";
    request.condition = CompileConditionScript("car.speed > last_improvement.speed").program;
    Check(request.condition.has_value(), "bad Last Improvement fixture");
    return request;
}
inline SearchRequest Stunts(const char *packs, const char *replay) {
    SearchRequest request{packs,replay};
    request.backend = PhysicsBackend::OptimizedCpu;
    request.simulationHorizonMs = 14400u;
    request.validationSeed = 519033u;
    auto parsed = ParseInputScript(ExtractReplayInputScript(packs,replay));
    Check(static_cast<bool>(parsed), "read the actual Stunts replay inputs");
    request.baseInputCommands = std::move(parsed.commands);
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    request.modifiers = {{insertion->id,insertion->defaultSettings}};
    auto &pass = request.modifiers.front().settings;
    pass["minTimeMs"] = "13790";
    pass["maxTimeMs"] = "14270";
    pass["seed"] = "57";
    pass["steerEnabled"] = "false";
    pass["accelerateEnabled"] = "false";
    pass["brakeEnabled"] = "true";
    pass["brakeMinCount"] = pass["brakeMaxCount"] = "1";
    pass["brakeMaxHoldMs"] = "120";
    request.evaluationTarget = {kScriptedTargetEvaluationId,DefaultScriptedTargetOptionSettings()};
    request.evaluationTarget.settings["script"] = "max car.points * 2 + race.stunts";
    request.evaluationTarget.settings["minTimeMs"] = "13790";
    request.evaluationTarget.settings["maxTimeMs"] = "14380";
    request.condition = CompileConditionScript(
            "always 0.1-0.2: car.points = 0\nonce 13.79-14.38: race.stunts > 2\ncar.points > 2").program;
    Check(request.condition.has_value(),"compile plain, Always, Once Stunts expressions");
    return request;
}

// A12's recorded CP1 is collected at 6380 ms; the wheel-aware pre-contact
// score in car_trigger_search_tests is 0.8395097234 m at 6370 ms.
inline SearchRequest Trigger(const char *packs, const char *replay) {
    SearchRequest request{packs,replay};
    request.simulationHorizonMs = 6430u;
    request.baseInputCommands = ParseInputScript(ExtractReplayInputScript(packs, replay)).commands;
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    const auto *const target = FindEvaluationTarget(kScriptedTargetEvaluationId);
    Check(insertion != nullptr && target != nullptr, "car-trigger smoke algorithms unavailable");
    auto pass = insertion->defaultSettings;
    pass["seed"] = "8413";
    pass["minTimeMs"] = "5970";
    pass["maxTimeMs"] = "6300";
    pass["steerMode"] = "absolute";
    pass["steerMinCount"] = pass["steerMaxCount"] = "1";
    pass["steerMinHoldMs"] = "60";
    pass["steerMaxHoldMs"] = "100";
    request.modifiers = {{insertion->id, pass}};
    auto scored = target->defaultSettings;
    scored["minTimeMs"] = scored["maxTimeMs"] = "6370";
    const std::string call = "distance(car, checkpoint(0))";
    scored["script"] = "min " + call;
    request.evaluationTarget = {target->id, scored};
    auto compiled = CompileConditionScript(call + " < " + "1.139510");
    Check(compiled.program.has_value(), "car-to-trigger condition did not compile");
    request.condition = std::move(compiled.program);
    return request;
}
// A single fixed-tick brake operation deliberately makes the winning input bytes
// independent of which worker grew a Tree/Adaptive leaf. The real search engine
// still draws/simulates leaves; only the qualifying candidate can score.
inline SearchRequest AttemptWindow(std::string_view feature, const char* packs, const char* replay) {
    SearchRequest r{packs,replay};
    const auto inputs = ParseInputScript(ExtractReplayInputScript(packs, replay));
    Check(inputs && !inputs.commands.empty(), "missing A12 input commands");
    r.baseInputCommands = inputs.commands;
    r.simulationHorizonMs = 1400u;
    std::string_view strategy;
    if (feature.substr(0,12) == "window-basic") strategy = kBasicBruteForceSearchId;
    else if (feature.substr(0,11) == "window-tree") strategy = kTreeSearchId;
    else if (feature.substr(0,15) == "window-adaptive") strategy = kAdaptiveEscalationSearchId;
    else throw std::invalid_argument("invalid attempt-window strategy");
    const auto *a = FindSearchAlgorithm(std::string(strategy));
    const auto *m = FindModifier(kInputInsertionModifierId);
    const auto *t = FindEvaluationTarget(kScriptedTargetEvaluationId);
    Check(a && m && t,"missing attempt-window strategy or target");
    r.searchAlgorithm = {a->id, a->defaultSettings};
    auto &settings = r.searchAlgorithm.settings;
    for (const auto &row : {std::pair{"autoPromoteBest","false"}, {"segmentCount","4"},
                            {"leafCount","4"}, {"flatWorkerCount","0"}})
        if (settings.count(row.first)) settings[row.first] = row.second;
    r.modifiers = {{m->id,m->defaultSettings}};
    auto &pass = r.modifiers.front().settings;
    pass["seed"]="8413"; pass["minTimeMs"]=pass["maxTimeMs"]="600";
    pass["steerEnabled"]="false";pass["brakeEnabled"]="true";
    pass["brakeMinCount"]=pass["brakeMaxCount"]="1";pass["brakeMaxHoldMs"]="0";
    r.evaluationTarget = {t->id,t->defaultSettings};
    auto &score = r.evaluationTarget.settings;
    score["minTimeMs"]=score["maxTimeMs"]="800";score["script"]="max car.speed";
    const auto suffix=feature.substr(feature.find('-',7)+1u);
    const char* rule =
            suffix=="once" ? "once 0.20-0.22: iterations = 2" :
            suffix=="always" ? "always 0.20-0.22: iterations = 3" :
            suffix=="none" ? "once 0.20-0.22: iterations = 8" :
            suffix=="clock" ? "always 0.20-0.22: iterations = 2 and time_since(last_restart.time) >= 0.65" :
            suffix=="improvement-clock" ?
                 "always 0.20-0.22: iterations = 1 or (iterations = 2 and time_since(last_restart.time) >= 0.65 and time_since(last_improvement.time) < 0.65)\n"
                 "(iterations = 1 and race.time < 0.31) or (iterations = 2 and race.time > 0.79)" : nullptr;
    if(suffix=="improvement-clock") {
        // The real speed at 300 ms qualifies the first mutation. The
        // second must physically beat that speed at 800 ms and qualify
        // against the clock of the first win; search metadata is not a target.
        score["minTimeMs"]="300"; pass["maxTimeMs"]="640"; pass["brakeMaxHoldMs"]="30";
    }
    Check(rule, "unknown window test rule");
    auto condition=CompileConditionScript(rule);
    if (!condition.program) throw std::invalid_argument(condition.error.value_or("invalid window fixture"));
    r.condition=std::move(condition.program);
    return r;
}
// Readings of the latest ticks. The window's first ticks have no value yet, so a
// worker that counted a tick more or less, or lost one, scores differently.
inline SearchRequest History(const char *packs, const char *replay, bool condition) {
    auto request = Steering(packs, replay);
    auto &pass = request.modifiers.front().settings;
    pass["steerMode"] = "offset";
    pass["minTimeMs"] = "0";
    pass["maxTimeMs"] = "1400";
    pass["steerMinCount"] = pass["steerMaxCount"] = "3";
    auto &target = request.evaluationTarget.settings;
    target["minTimeMs"] = "600";
    target["maxTimeMs"] = "1500";
    target["script"] = condition ? "max car.speed"
            : "max car.speed - ticks_ago(12, car.speed) + max_ticks(32, abs(car.velocity.localyaw)) + "
              "0.01 * sum_ticks(9, abs(car.velocity.localroll)) + "
              "ticks_at_least(20, 32, abs(car.velocity.localyaw) > 0.1)";
    if (condition) {
        auto compiled = CompileConditionScript(
                "ticks_at_least(6, 10, abs(car.velocity.localyaw) > 0.05)\n"
                "once 0.8-1.2: sum_ticks(16, abs(car.velocity.localyaw)) * 0.01 > 0.02\n"
                "always 0.5-1.4: car.speed >= max_ticks(2, ticks_ago(5, car.speed)) - 2");
        Check(compiled.program.has_value(), "bad latest-ticks fixture");
        request.condition = std::move(compiled.program);
    }
    return request;
}
struct Case { SearchRequest request; std::uint64_t attempts; };
inline Case Fixture(std::string_view feature, const char *packs, const char *replay) {
    if (feature.substr(0,7) == "window-") return {AttemptWindow(feature,packs,replay),4};
    if (feature == "history-custom") return {History(packs,replay,false), 48};
    if (feature == "history-condition") return {History(packs,replay,true), 48};
    if (feature == "last") return {Last(packs,replay), 32};
    // The same rule with segments, windows, a custom target, and new bests
    // built on.
    if (feature == "last-tree" || feature == "last-adaptive") {
        auto request = Last(packs, replay);
        const auto *const strategy = FindSearchAlgorithm(feature == "last-adaptive" ? kAdaptiveEscalationSearchId : kTreeSearchId);
        const auto *const target = FindEvaluationTarget(kScriptedTargetEvaluationId);
        Check(strategy && target, "missing algorithms in the last-improvement fixture");
        request.searchAlgorithm = {strategy->id, strategy->defaultSettings};
        auto &settings = request.searchAlgorithm.settings;
        settings["segmentCount"] = feature == "last-adaptive" ? "2" : "3";
        settings["autoPromoteBest"] = "true";
        if (feature == "last-adaptive") settings["escalateAfterTrees"] = "1";
        else settings["branchedSegmentCount"] = "2";
        request.evaluationTarget = {target->id, target->defaultSettings};
        request.evaluationTarget.settings["minTimeMs"] = "1200";
        request.evaluationTarget.settings["maxTimeMs"] = "1250";
        request.evaluationTarget.settings["script"] = "max car.speed";
        request.condition = CompileConditionScript("car.speed > last_improvement.speed\n"
                                                   "always 1.30-1.40: input.accelerate = 1").program;
        Check(request.condition.has_value(), "bad Last Improvement fixture");
        return {std::move(request), 24};
    }
    if (feature == "trigger") return {Trigger(packs,replay), 12};
    // An anti-trigger on the way of the best run, a box or a concave shape:
    // the room must reject the same attempts as the Reference CPU. A reading
    // of the latest ticks that always holds puts the search among those whose
    // room shares are fixed, so the room tries the same attempts as one CPU.
    if (feature == "anti-box" || feature == "anti-shape") {
        const auto found = forevertas_tests::MakeAntiTriggerCase(packs, replay);
        AntiTriggerRule rule;
        rule.trigger = "Gate";
        rule.toMs = 1600;
        const auto compiled = CompileConditionScript(
                WriteAntiTriggerRule(rule) + "\nalways 0.00-1.60: ticks_at_least(1, 1, car.speed >= 0)", {},
                {found.triggers[feature == "anti-shape" ? 1u : 0u]});
        Check(compiled.program.has_value(), "bad anti-trigger room fixture");
        SearchRequest request = found.request;
        request.condition = compiled.program;
        Check(RequestUsesExtendedSearchFamily(request), "anti-trigger room fixture has no fixed shares");
        return {std::move(request), forevertas_tests::kAntiTriggerAttempts};
    }
    if (feature == "stunts") return {Stunts(packs,replay), 16};
    throw std::invalid_argument("unknown feature");
}
} // namespace room_parity
