// Real searches whose conditions and Custom targets read the latest ticks, on
// one engine: every engine must pick the attempts the reference does, and a
// best's score must be the one counted here from its own run's frames.
#include "conditions/condition_program.h"
#include "evaluators/built_in_targets.h"
#include "evaluators/trigger_entry_events.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace forevertas;
using Frames = std::vector<SearchTimelineFrame>;
using Reading = std::optional<double>;

void Check(bool okay, const std::string &why) {
    if (!okay) throw std::runtime_error(why);
}

double Speed(const SearchTimelineFrame &f) {
    return std::sqrt(static_cast<double>(f.linearSpeedX) * f.linearSpeedX + static_cast<double>(f.linearSpeedY) * f.linearSpeedY +
                     static_cast<double>(f.linearSpeedZ) * f.linearSpeedZ);
}

// The last n frames before and at `at`, oldest first; none when the first of
// them is before `fromMs`.
template <class Read>
std::vector<double> Last(const Frames &frames, std::size_t at, unsigned n, std::int64_t fromMs, Read read) {
    if (at + 1u < n || frames[at + 1u - n].timeMs < fromMs) return {};
    std::vector<double> values;
    for (std::size_t i = at + 1u - n; i <= at; ++i) values.push_back(read(frames[i]));
    return values;
}
Reading Sum(const std::vector<double> &values) {
    double total = 0.0;
    for (const double value : values) total += value;
    return values.empty() ? Reading() : Reading(total);
}
Reading Largest(const std::vector<double> &values) {
    return values.empty() ? Reading() : Reading(*std::max_element(values.begin(), values.end()));
}
Reading Oldest(const std::vector<double> &values) { return values.empty() ? Reading() : Reading(values.front()); }

constexpr std::int64_t kScoreFromMs = 1500, kScoreToMs = 3000, kChangeFromMs = 1200, kChangeToMs = 2800;

// A case: its scripts, and what it is worth on a tick of a run (none: the
// tick does not count). `goalFromMs`: the first tick a Custom target reads.
struct Case {
    const char *name;
    std::string conditions;
    std::string target;
    std::function<Reading(const Frames &, std::size_t)> value;
    bool afterwards = false;   // (windows: the value of a run needs them met)
    std::uint64_t firstWinner = 0u;   // the conditions let no attempt before this one through
    ConditionTriggers triggers = {};   // the map's boxes and shapes
};

const auto kBrake = [](const SearchTimelineFrame &f) { return static_cast<double>(f.brake > 0.5f); };
const auto kSteer = [](const SearchTimelineFrame &f) { return std::abs(static_cast<double>(f.steering)); };

// Entry time + speed, worked out from a run's frames: the Box or shape target's
// own entry, and the distance as a condition measures it.
Case EntryCase(const char *name, const ConditionTrigger &trigger) {
    const auto distance = [trigger](const SearchTimelineFrame &f) {
        std::ostringstream point;
        point << std::setprecision(17) << "distance((" << f.positionX << ", " << f.positionY << ", " << f.positionZ << "), zone)";
        return CompileScalarExpression(point.str(), {}, {trigger}).program->Evaluate({}, {}, {}).value();
    };
    Case test{name, "", SetScriptLet(FindBuiltInTarget("Entry time + speed")->kinds.front().script, "trigger", "zone"),
              [trigger, distance](const Frames &f, std::size_t i) -> Reading {
                  std::vector<TriggerTraceFrame> trace;
                  for (std::size_t k = 0u; k <= i; ++k)
                      if (f[k].timeMs >= kScoreFromMs - 10) trace.push_back({f[k].timeMs, f[k].positionX, f[k].positionY, f[k].positionZ});
                  const auto events = TriggerEntryEvents({trigger}, trace, 10u);
                  const double closer = 1.0 / (1.0 + distance(f[i]));
                  if (events.empty() || events.front().timeMs <= static_cast<double>(f[i - 1u].timeMs)) return closer;
                  const double part = (events.front().timeMs - static_cast<double>(f[i - 1u].timeMs)) / 10.0;
                  const auto at = [part](float a, float b) { return a + (static_cast<double>(b) - a) * part; };
                  const double x = at(f[i - 1u].linearSpeedX, f[i].linearSpeedX), y = at(f[i - 1u].linearSpeedY, f[i].linearSpeedY),
                               z = at(f[i - 1u].linearSpeedZ, f[i].linearSpeedZ), speed = std::sqrt(x * x + y * y + z * z);
                  return std::max(closer, 1.0 + 0.5 / (1.0 + events.front().timeMs / 1000.0) + 0.5 * speed / (10.0 + speed));
              }};
    test.triggers = {trigger};
    return test;
}

// `base`: a frame of the base run. A box and a shape beside it, which only an
// attempt that steers gets into, and a shape above it that none reaches.
std::vector<Case> EntryCases(const SearchTimelineFrame &base) {
    const double speed = std::hypot(base.linearSpeedX, base.linearSpeedZ);
    Check(speed > 1.0, "the base run stands still");
    const double x = base.positionX - 1.6 * base.linearSpeedZ / speed, z = base.positionZ + 1.6 * base.linearSpeedX / speed;
    ConditionTrigger box;
    box.name = "Zone";
    box.x = x, box.y = base.positionY, box.z = z;
    box.sizeX = box.sizeZ = 2.0, box.sizeY = 6.0;
    ConditionTrigger shape;
    shape.kind = ConditionTrigger::Kind::Shape;
    shape.name = "Zone";
    shape.plane = 1;
    shape.x = x, shape.y = base.positionY - 3.0, shape.z = z;
    shape.depth = 6.0;
    shape.polygon = {{-1.5, -1.5}, {1.5, -1.5}, {1.5, 1.5}, {0.5, 1.5}, {0.0, 0.0}, {-0.5, 1.5}, {-1.5, 1.5}};
    ConditionTrigger above = shape;
    above.y += 40.0;
    return {EntryCase("entry-box", box), EntryCase("entry-shape", shape), EntryCase("entry-missed", above)};
}

std::vector<Case> Cases() {
    std::vector<Case> cases;
    cases.push_back({"target-values", "", "max sum_ticks(8, car.speed) - 8 * ticks_ago(7, car.speed) + max_ticks(32, car.speed)",
                     [](const Frames &f, std::size_t i) -> Reading {
                         const auto sum = Sum(Last(f, i, 8u, kScoreFromMs, Speed));
                         const auto oldest = Oldest(Last(f, i, 8u, kScoreFromMs, Speed));
                         const auto largest = Largest(Last(f, i, 32u, kScoreFromMs, Speed));
                         return largest ? Reading(*sum - 8.0 * *oldest + *largest) : Reading();
                     }});
    cases.push_back({"target-count", "", "max 100 * ticks_at_least(3, 5, input.brake = 1) + car.speed",
                     [](const Frames &f, std::size_t i) -> Reading {
                         const auto braked = Sum(Last(f, i, 5u, kScoreFromMs, kBrake));
                         return braked ? Reading((*braked >= 3.0 ? 100.0 : 0.0) + Speed(f[i])) : Reading();
                     }});
    // (the target's own readings go on over the ticks the conditions refuse)
    cases.push_back({"target-between", "race.time > 1.995 and race.time < 2.005", "max ticks_ago(20, car.speed) - car.speed",
                     [](const Frames &f, std::size_t i) -> Reading {
                         const auto before = Oldest(Last(f, i, 21u, kScoreFromMs, Speed));
                         return f[i].timeMs == 2000 && before ? Reading(*before - Speed(f[i])) : Reading();
                     }});
    // (the conditions' readings start before the first tick that counts)
    cases.push_back({"conditions", "ticks_at_least(6, 8, input.brake = 1) or ticks_ago(12, car.speed) > car.speed", "max car.speed",
                     [](const Frames &f, std::size_t i) -> Reading {
                         const auto braked = Sum(Last(f, i, 8u, 0, kBrake)), before = Oldest(Last(f, i, 13u, 0, Speed));
                         return braked && before && (*braked >= 6.0 || *before > Speed(f[i])) ? Reading(Speed(f[i])) : Reading();
                     }});
    cases.push_back({"windows", "once 1.30-2.90: ticks_at_least(4, 4, input.brake = 1)\n"
                                "always 1.21-1.26: max_ticks(3, car.speed) < 500\nsum_ticks(6, input.brake) = 0",
                     "max car.speed",
                     [](const Frames &f, std::size_t i) -> Reading {
                         const auto braked = Sum(Last(f, i, 6u, 0, kBrake));
                         return braked && *braked == 0.0 ? Reading(Speed(f[i])) : Reading();
                     }, true});
    // (rules that read the attempt's number are judged from the start of every attempt, in the ticks they share too:
    // attempt k counts as iteration k + 1)
    cases.push_back({"attempt-number", "iterations >= 3 and ticks_ago(9, car.speed) > 1", "max sum_ticks(4, abs(input.steer) / 65536) + car.speed",
                     [](const Frames &f, std::size_t i) -> Reading {
                         const auto steer = Sum(Last(f, i, 4u, kScoreFromMs, kSteer));
                         return steer ? Reading(*steer + Speed(f[i])) : Reading();
                     }, false, 2u});
    // (decided at 0.50-0.60 s, before any attempt differs from the base)
    cases.push_back({"attempt-window", "once 0.50-0.60: iterations >= 71 and ticks_ago(5, car.speed) > 0", "max car.speed",
                     [](const Frames &f, std::size_t i) -> Reading { return Speed(f[i]); }, false, 70u});
    cases.push_back({"attempt-late-window", "always 1.50-2.90: iterations >= 71 or iterations < 1\niterations >= 75", "max car.speed",
                     [](const Frames &f, std::size_t i) -> Reading { return Speed(f[i]); }, false, 74u});
    // (the search clock too: always true, unless an engine reads no clock)
    cases.push_back({"attempt-clock", "once 0.50-0.60: iterations >= 66 and time_since(last_restart.time) >= 0 and "
                                      "time_since(last_restart.time) < 100000 and last_restart.time > 1000000", "max car.speed",
                     [](const Frames &f, std::size_t i) -> Reading { return Speed(f[i]); }, false, 65u});
    // (a reading inside another one: the inner one as it was at each tick the outer one looks at)
    cases.push_back({"nested-target", "", "max max_ticks(6, sum_ticks(4, car.speed)) - 4 * ticks_ago(5, ticks_ago(3, car.speed)) + "
                                          "10 * sum_ticks(5, ticks_at_least(2, 3, input.brake = 1))",
                     [](const Frames &f, std::size_t i) -> Reading {
                         const auto oldest = Oldest(Last(f, i, 9u, kScoreFromMs, Speed));
                         if (!oldest) return {};
                         double largest = 0.0, braked = 0.0;
                         for (std::size_t back = 0u; back < 6u; ++back) largest = std::max(largest, *Sum(Last(f, i - back, 4u, kScoreFromMs, Speed)));
                         for (std::size_t back = 0u; back < 5u; ++back) braked += *Sum(Last(f, i - back, 3u, kScoreFromMs, kBrake)) >= 2.0;
                         return largest - 4.0 * *oldest + 10.0 * braked;
                     }});
    cases.push_back({"nested-conditions", "ticks_ago(10, ticks_at_least(3, 5, input.brake = 1))\n"
                                          "max_ticks(4, sum_ticks(3, input.brake)) = 0 or car.speed > 1\n"
                                          "always 1.0-3.0: ticks_ago(31, ticks_ago(31, car.speed)) < 500",
                     "max car.speed",
                     [](const Frames &f, std::size_t i) -> Reading {
                         if (i < 14u) return {};
                         const auto braked = Sum(Last(f, i - 10u, 5u, 0, kBrake));
                         return braked && *braked >= 3.0 && Speed(f[i]) > 1.0 ? Reading(Speed(f[i])) : Reading();
                     }});
    cases.push_back({"nested-deepest", "", "max " + [] {
                         std::string value = "car.speed";
                         for (int depth = 0; depth < 8; ++depth) value = (depth % 2 == 0 ? "ticks_ago(9, " : "max_ticks(8, ") + value + ")";
                         return value;
                     }(),
                     [](const Frames &f, std::size_t i) -> Reading {
                         // (4 x 9 ticks ago, the largest of the 4 x 7 + 1 ticks up to there)
                         const auto all = Last(f, i, 65u, kScoreFromMs, Speed);
                         return all.empty() ? Reading() : Reading(*std::max_element(all.begin(), all.begin() + 29));
                     }});
    cases.push_back({"all-places", "ticks_ago(1, car.speed) > 1 and ticks_ago(2, car.speed) > 1 and ticks_at_least(1, 3, car.speed > 1) and "
                                   "sum_ticks(4, car.speed) > 1",
                     "max ticks_ago(3, car.speed) + ticks_ago(31, car.speed)\nmax max_ticks(5, abs(input.steer))\n"
                     "min ticks_at_least(2, 6, input.brake = 1)",
                     [](const Frames &f, std::size_t i) -> Reading {
                         const auto far = Oldest(Last(f, i, 32u, kScoreFromMs, Speed)), near = Oldest(Last(f, i, 4u, kScoreFromMs, Speed));
                         return far ? Reading(*far + *near) : Reading();
                     }});
    // Six readings on one line, as a long Custom target has them. (The engines are compared with each other.)
    cases.push_back({"six-readings", "",
                     "let was = ticks_ago(8, car.speed)\nlet before = ticks_ago(23, car.speed)\n"
                     "let flying = sum_ticks(8, 1 - car.wheels.frontleft.groundcontact) / 7\n"
                     "let kept = car.speed / max(1, max_ticks(24, car.speed))\n"
                     "let height = car.y - ticks_ago(8, car.y)\n"
                     "let grounded = sum_ticks(24, car.wheels.backleft.groundcontact) / 24\n"
                     "max was + 0.1 * before + min(1, flying) + kept + height + grounded\n", {}});
    return cases;
}

struct Engine {
    PhysicsBackend backend = PhysicsBackend::OptimizedCpu;
    std::uint32_t parallel = 1u;
    const char *algorithm = kBasicBruteForceSearchId;
};

SearchResult Run(const char *packs, const char *replay, const Case &test, const Engine &engine) {
    SearchRequest request{packs, replay};
    request.backend = engine.backend;
    request.parallelSampleCount = engine.parallel;
    request.simulationHorizonMs = 3200u;
    request.baseInputCommands = ParseInputScript("0.00 press up\n1.60-1.70 press down").commands;
    const auto *const algorithm = FindSearchAlgorithm(engine.algorithm);
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    const auto *const target = FindEvaluationTarget(kScriptedTargetEvaluationId);
    Check(algorithm && insertion && target, "missing search parts");
    request.searchAlgorithm = {algorithm->id, algorithm->defaultSettings};
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    request.modifiers = {{insertion->id, insertion->defaultSettings}};
    auto &pass = request.modifiers.front().settings;
    pass["seed"] = "8413";
    pass["minTimeMs"] = std::to_string(kChangeFromMs);
    pass["maxTimeMs"] = std::to_string(kChangeToMs);
    pass["accelerateEnabled"] = "false";
    pass["steerEnabled"] = pass["brakeEnabled"] = "true";
    pass["brakeMinCount"] = "1";
    pass["brakeMaxCount"] = "3";
    pass["brakeMaxHoldMs"] = "120";
    request.evaluationTarget = {target->id, target->defaultSettings};
    request.evaluationTarget.settings["minTimeMs"] = std::to_string(kScoreFromMs);
    request.evaluationTarget.settings["maxTimeMs"] = std::to_string(kScoreToMs);
    request.evaluationTarget.settings["script"] = test.target;
    if (!test.triggers.empty()) request.evaluationTarget.settings["triggers"] = EncodeConditionTriggers(test.triggers);
    if (!test.conditions.empty()) {
        const auto compiled = CompileConditionScript(test.conditions);
        Check(compiled.program.has_value(), compiled.error.value_or("no conditions"));
        request.condition = compiled.program;
    }
    SearchRunControl control;
    control.iterationLimit = 96u;
    control.sampleBestTimeline = true;
    control.sampleImprovementTimelines = false;
    unsigned turns = 0u;
    if (IsGpuBackend(engine.backend)) {
        const auto expected = engine.backend == PhysicsBackend::Cuda ? forevervalidator::SimulationBackend::Cuda
                                                                     : forevervalidator::SimulationBackend::Hip;
        control.deviceTurn = [&turns, expected](auto route, auto) {
            Check(route == expected, "another device was used");
            ++turns;
            return true;
        };
    }
    const auto result = RunSearch(request, &control);
    Check(!control.deviceTurn || turns >= 2u, "the device judged nothing");
    // (a turn is taken before the engine decides who works: only its launches show that the GPU did)
    if (IsGpuBackend(engine.backend)) std::cout << "  " << result.deviceBatches << " batches on the GPU\n";
    Check((result.deviceBatches != 0u) == IsGpuBackend(engine.backend), "the attempts did not run on the device asked for");
    Check(result.winnerSource != SearchWinnerSource::Mutation || result.winningIterationIndex.value_or(0u) >= test.firstWinner,
          "an attempt the conditions refuse won");
    // (Tree and Adaptive try other changes than Basic: the base may stay the best)
    Check(result.winnerSource == SearchWinnerSource::Mutation || engine.algorithm != Engine().algorithm, "no attempt beat the base");
    return result;
}

// The best's score against its own frames.
void CheckScore(const Case &test, const SearchResult &result) {
    const Frames &frames = result.bestTimeline;
    double best = -std::numeric_limits<double>::infinity();
    std::int64_t bestMs = 0;
    for (std::size_t i = 0u; i < frames.size(); ++i) {
        if (frames[i].timeMs < kScoreFromMs || frames[i].timeMs > kScoreToMs) continue;
        const auto value = test.value(frames, i);
        if (value && *value > best) best = *value, bestMs = frames[i].timeMs;
    }
    std::cout << std::setprecision(12) << "  score " << result.bestScore << " at " << result.bestEvaluationTimeMs << ", counted " << best
              << " at " << bestMs << ", attempt " << result.winningIterationIndex.value_or(0u) << '\n';
    Check(std::abs(result.bestScore - best) <= 1e-9 * std::max(1.0, std::abs(best)) &&
          result.bestEvaluationTimeMs == static_cast<double>(bestMs), "the score is not its own run's");
    if (!test.afterwards) return;
    bool met = false;
    for (std::size_t i = 0u; i < frames.size(); ++i) {
        const auto braked = Sum(Last(frames, i, 4u, 0, kBrake));
        met = met || (frames[i].timeMs >= 1300 && frames[i].timeMs <= 2900 && braked && *braked == 4.0);
    }
    Check(met, "the best does not meet the once rule");
}

void Same(const SearchResult &a, const SearchResult &b) {
    Check(a.winningIterationIndex == b.winningIterationIndex && a.bestScore == b.bestScore && a.metricValues == b.metricValues &&
          a.bestEvaluationTimeMs == b.bestEvaluationTimeMs &&
          std::equal(a.bestInputs.begin(), a.bestInputs.end(), b.bestInputs.begin(), b.bestInputs.end(), SameInputEvent),
          "two engines disagree on the best");
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 4 && argc != 5) {
        std::cerr << "usage: forevertas-latest-ticks-search-tests "
                     "(reference|multi|tree|adaptive|cuda|hip) PACKS REPLAY [CASE|part=N/M]\n";
        return 2;
    }
    const std::string mode = argv[1];
    std::string only = argc == 5 ? argv[4] : "";
    // Every M-th case from the N-th: a test takes at most a minute.
    std::size_t part = 0u, parts = 1u;
    if (only.rfind("part=", 0) == 0) {
        const std::size_t slash = only.find('/');
        if (slash == std::string::npos) return 2;
        part = std::stoul(only.substr(5, slash - 5)) - 1u;
        parts = std::stoul(only.substr(slash + 1));
        if (part >= parts) return 2;
        only.clear();
    }
    Engine engine;
    const Engine exact;
    if (mode == "reference") engine.backend = PhysicsBackend::Reference;
    else if (mode == "multi") engine = {PhysicsBackend::MultiThreadedCpu, 4u};
    else if (mode == "tree") engine.algorithm = kTreeSearchId;
    else if (mode == "adaptive") engine.algorithm = kAdaptiveEscalationSearchId;
    else if (mode == "cuda") engine = {PhysicsBackend::Cuda, 32u};
    else if (mode == "hip") engine = {PhysicsBackend::Hip, 32u};
    else return 2;
    const bool ownAttempts = mode == "tree" || mode == "adaptive";
    int failures = 0;
    std::vector<Case> cases = Cases();
    if (only.empty() || only.rfind("entry-", 0) == 0) {
        const auto frames = Run(argv[2], argv[3], cases.front(), exact).bestTimeline;
        const auto at = std::find_if(frames.begin(), frames.end(), [](const auto &frame) { return frame.timeMs == 2400; });
        if (at == frames.end()) return std::cerr << "the base run has no frame at 2.4 s\n", 1;
        for (Case &test : EntryCases(*at)) cases.push_back(std::move(test));
    }
    for (std::size_t index = 0; index < cases.size(); ++index) {
        const Case &test = cases[index];
        if (index % parts != part || (!only.empty() && only != test.name)) continue;
        std::cout << mode << ' ' << test.name << '\n';
        try {
            const auto result = Run(argv[2], argv[3], test, engine);
            if (test.value) CheckScore(test, result);
            // the same attempts on the CPU
            if (!ownAttempts) Same(result, Run(argv[2], argv[3], test, exact));
        } catch (const std::exception &error) {
            std::cout << "  FAILED: " << error.what() << '\n';
            ++failures;
        }
    }
    return failures == 0 ? 0 : 1;
}
