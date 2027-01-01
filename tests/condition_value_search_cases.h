#ifndef FOREVERTAS_TESTS_CONDITION_VALUE_SEARCH_CASES_H
#define FOREVERTAS_TESTS_CONDITION_VALUE_SEARCH_CASES_H

// Searches whose best run depends on the values conditions read, and on the
// time a target gives its best: a graphics card finds what Reference finds.

#include "conditions/condition_program.h"
#include "mutations/input_event_formatter.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "replay_file_io.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"

#include <forevervalidator/experimental/physics_sandbox.h>
#include <forevervalidator/native.h>

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>

namespace forevertas_tests {

inline bool SameBest(const forevertas::SearchResult &a, const forevertas::SearchResult &b, const std::string &label) {
    const bool same = a.winnerSource == b.winnerSource && a.winningIterationIndex == b.winningIterationIndex &&
            a.winningMutationCount == b.winningMutationCount && a.bestScore == b.bestScore &&
            a.bestEvaluationTimeMs == b.bestEvaluationTimeMs && a.objectiveScores == b.objectiveScores &&
            a.metricValues == b.metricValues && a.iterations == b.iterations &&
            std::equal(a.bestInputs.begin(), a.bestInputs.end(), b.bestInputs.begin(), b.bestInputs.end(),
                       [](const auto &x, const auto &y) { return forevertas::SameInputEvent(x, y); });
    if (!same) {
        std::cerr << label << ": the processor has " << a.bestScore << " at " << a.bestEvaluationTimeMs << " ms (attempt "
                  << (a.winningIterationIndex ? std::to_string(*a.winningIterationIndex) : "none") << "), this "
                  << b.bestScore << " at " << b.bestEvaluationTimeMs << " ms (attempt "
                  << (b.winningIterationIndex ? std::to_string(*b.winningIterationIndex) : "none") << ")\n";
    }
    return same;
}

// values: the fastest car at 1 s, of those a condition lets through (the
// car's own velocity, the tick's inputs and race time, the map's counts).
// times: the earliest moment of a condition (race time, inputs, burnouts),
// and a custom target's time.
inline bool CheckConditionValues(const char *packs, const char *replay, forevertas::PhysicsBackend gpu, bool times) {
    using namespace forevertas;
    // (a drive of its own: whether the conditions can be met must not depend on how the replay steers)
    const std::string driving = "0.00 press up\n0.30 steer -20000\n0.92 steer 20000\n";
    const auto option = [](const auto *registration) {
        if (registration == nullptr) throw std::runtime_error("missing condition value search option");
        return OptionConfiguration{registration->id, registration->defaultSettings};
    };
    const auto same = [&](const std::string &inputs, const OptionConfiguration &target, std::uint32_t horizonMs,
                          const std::string &condition, double *timeMs = nullptr) {
        SearchRequest request{packs, replay};
        const auto parsed = ParseInputScript(inputs);
        if (!parsed) throw std::runtime_error(*parsed.error);
        request.baseInputCommands = parsed.commands;
        request.simulationHorizonMs = horizonMs;
        request.searchAlgorithm.settings["autoPromoteBest"] = "false";
        request.modifiers = {option(FindModifier(kRandomSteeringModifierId))};
        request.modifiers.front().settings["minTimeMs"] = "0";
        request.modifiers.front().settings["maxTimeMs"] = "900";
        request.evaluationTarget = target;
        const ConditionCompileResult compiled = CompileConditionScript(condition);
        if (compiled.error) throw std::runtime_error(*compiled.error);
        request.condition = compiled.program;
        const auto run = [&](PhysicsBackend backend) {
            request.backend = backend;
            request.parallelSampleCount = backend == gpu ? 32u : 1u;
            SearchRunControl control;
            control.iterationLimit = 32u;
            control.reuseLoadedSandbox = true;
            return RunSearch(request, &control);
        };
        const std::string label = target.id + (condition.empty() ? "" : ", " + condition);
        std::cout << label << std::flush;
        const SearchResult reference = run(PhysicsBackend::Reference);
        std::cout << ": " << reference.bestScore << " (" << reference.bestEvaluationDescription << ")" << std::endl;
        const bool cpu = SameBest(reference, run(PhysicsBackend::OptimizedCpu), "optimized CPU, " + label);
        const bool card = SameBest(reference, run(gpu), "graphics card, " + label);
        if (timeMs != nullptr) *timeMs = reference.bestEvaluationTimeMs;
        return cpu && card;
    };
    bool okay = true;
    if (!times) {
        OptionConfiguration velocity = option(FindEvaluationTarget(kVelocityEvaluationId));
        velocity.settings["minTimeMs"] = "1000";
        velocity.settings["maxTimeMs"] = "1000";
        for (const char *const condition :
             {"car.localvel.z > 1", "car.localvel.x > 0", "race.time = 1 AND map.laps = 1 AND map.cps > 0",
              "input.accelerate = 1 AND input.brake = 0", "input.steer > 0",
              "abs(car.vel.x) < 50 AND round(kmh(car.speed)) > 10",
              "max(car.y, 0) - min(car.y, 0) >= 0 AND sqrt(car.speed * car.speed) > 1"}) {
            okay &= same(driving, velocity, 1010u, condition);
        }
        return okay;
    }
    OptionConfiguration time = option(FindEvaluationTarget(kTimeEvaluationId));
    time.settings["minTimeMs"] = "0";
    time.settings["maxTimeMs"] = "2000";
    for (const char *const condition : {"race.time >= 0.5 AND input.accelerate = 1", "input.steer < -1000",
                                        "round(sqrt(race.time) * 10) >= 7 AND abs(min(input.steer, 0)) > 1000"}) {
        okay &= same(driving, time, 2010u, condition);
    }
    // throttle and brake from the start: spinning for 1 s, then fading out
    for (const char *const condition : {"car.burnout = 1 AND input.steer > 0", "car.burnout_phase = 3",
                                        "car.burnout = 0 AND race.time > 0.2"}) {
        okay &= same(driving + "0 press up\n0 press down\n0.60 rel down\n", time, 2010u, condition);
    }
    // a custom target's time is when its best was reached: the top speed of a
    // run braking from 1 s comes before the end of its window
    OptionConfiguration custom = option(FindEvaluationTarget(kScriptedTargetEvaluationId));
    custom.settings["minTimeMs"] = "500";
    custom.settings["maxTimeMs"] = "1500";
    custom.settings["script"] = "max car.speed";
    double timeMs = 0.0;
    okay &= same(driving + "1.00 press down\n", custom, 1510u, {}, &timeMs);
    if (!(timeMs < 1500.0)) {
        std::cerr << "custom target time was the end of its window\n";
        okay = false;
    }
    return okay;
}

// When the drive ends its first lap.
inline int FirstLapMs(const char *packs, const char *replay) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    const auto need = [](auto result) {
        if (!result) throw std::runtime_error(result.Error().diagnostic);
        return std::move(result).Value();
    };
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = 180000;
    auto sandbox = need(CreatePhysicsSandbox(need(OpenInstalledPackDirectory(packs)), options));
    const ReplayIdentity identity{replay};
    const auto bytes = need(forevertas::ReadReplayFileUtf8(replay, identity));
    need(sandbox.LoadReplay({bytes.data(), bytes.size()}, identity));
    const auto script = forevertas::ParseInputScript(forevertas::ExtractReplayInputScript(packs, replay));
    if (script.error) throw std::runtime_error(*script.error);
    const auto inputs = forevertas::BuildInputScriptBaseline(need(sandbox.ReadInputs()), script.commands, 10);
    if (inputs.error) throw std::runtime_error(*inputs.error);
    need(sandbox.ReplaceInputs(inputs.events));
    for (int tick = 0; tick < 18000; ++tick) {
        const auto view = need(sandbox.AdvanceTicks(1));
        if (view.completedLaps != 0u) return static_cast<int>(view.timeMs);
        if (view.raceCompleted) break;
    }
    throw std::runtime_error("the drive ends no lap");
}

// The earliest moment of conditions on the car's angles and car.cps, on a
// multilap drive with loops (Nations' C14-Endurance as recorded: 2 checkpoints
// a lap, a loop at 6 to 10 s; the first lap ends at 41.6 s in the game's own
// replay, and where another one of that map has it): the
// processor and a graphics card find the same best of 32 attempts, and it is
// past vertical, or the lap line.
inline bool CheckAnglesAndLaps(const char *packs, const char *replay, forevertas::PhysicsBackend gpu) {
    using namespace forevertas;
    const auto option = [](const auto *registration) {
        if (registration == nullptr) throw std::runtime_error("missing angle and lap search option");
        return OptionConfiguration{registration->id, registration->defaultSettings};
    };
    struct Case {
        const char *condition;
        int fromMs, untilMs, steerFromMs;
    };
    bool okay = true;
    const int lapSecond = FirstLapMs(packs, replay) / 1000 * 1000;
    for (const Case &item : {Case{"abs(deg(car.pitch)) > 120", 6000, 9000, 5000},
                             Case{"deg(car.pitch) < -110 AND abs(deg(car.roll)) < 45", 6000, 9000, 5000},
                             Case{"car.cps = 3 AND car.completed_laps = 1", lapSecond - 3000, lapSecond + 2000, lapSecond - 3000}}) {
        SearchRequest request{packs, replay};
        const auto parsed = ParseInputScript(ExtractReplayInputScript(packs, replay));
        if (!parsed) throw std::runtime_error(*parsed.error);
        request.baseInputCommands = parsed.commands;
        request.simulationHorizonMs = static_cast<std::uint32_t>(item.untilMs) + 10u;
        request.searchAlgorithm.settings["autoPromoteBest"] = "false";
        request.modifiers = {option(FindModifier(kSmoothSteeringModifierId))};
        request.modifiers.front().settings["minTimeMs"] = std::to_string(item.steerFromMs);
        request.modifiers.front().settings["maxTimeMs"] = std::to_string(item.steerFromMs + 2000);
        request.evaluationTarget = option(FindEvaluationTarget(kTimeEvaluationId));
        request.evaluationTarget.settings["minTimeMs"] = std::to_string(item.fromMs);
        request.evaluationTarget.settings["maxTimeMs"] = std::to_string(item.untilMs);
        const ConditionCompileResult compiled = CompileConditionScript(item.condition);
        if (compiled.error) throw std::runtime_error(*compiled.error);
        request.condition = compiled.program;
        const auto run = [&](PhysicsBackend backend) {
            request.backend = backend;
            request.parallelSampleCount = backend == gpu ? 32u : 1u;
            SearchRunControl control;
            control.iterationLimit = 32u;
            control.reuseLoadedSandbox = true;
            return RunSearch(request, &control);
        };
        const SearchResult cpu = run(PhysicsBackend::OptimizedCpu);
        std::cout << item.condition << ": " << cpu.bestScore << " at " << cpu.bestEvaluationTimeMs << " ms (attempt "
                  << (cpu.winningIterationIndex ? std::to_string(*cpu.winningIterationIndex) : "none") << ")" << std::endl;
        if (!(cpu.bestEvaluationTimeMs > item.fromMs && cpu.bestEvaluationTimeMs < item.untilMs)) {
            std::cerr << item.condition << ": was not reached inside its window\n";
            okay = false;
        }
        if (gpu != PhysicsBackend::OptimizedCpu) okay &= SameBest(cpu, run(gpu), std::string("graphics card, ") + item.condition);
    }
    return okay;
}

}  // namespace forevertas_tests

#endif
