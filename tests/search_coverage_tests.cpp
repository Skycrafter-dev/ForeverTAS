// Every kind of search on one engine: does it run, does it end with the CPU's result?
//
//   forevertas-search-coverage-tests ENGINE PACKS REPLAY [part=N/M] [only=TEXT] [attempts=N] [event=MS] [past-finish] [list] [speed=BATCH] [parts]
//
// ENGINE: cpu, multi, cuda, hip. One short search per kind, around the replay's first
// checkpoint (or finish, or event=MS; past-finish: a moment after the finish,
// with windows that the finish is in, where every attempt is over). An engine's best must be the
// optimized CPU's: score, time, winning attempt and attempts. A kind that an
// engine is known to refuse is named in KnownRefusals() with its message: the
// test fails when one starts to run too, so that the list stays true.
// "list" prints the results as a table without judging them. "speed" runs each
// kind once in batches of that size and prints its attempts a second. "parts"
// prints where the time goes between Start and the first attempts, for a map
// not yet loaded, for the search after it, and for one on the map that the
// race view shows, as in the app. The three have to end alike.
#include "conditions/condition_catalog.h"
#include "conditions/condition_program.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "replay_file_io.h"
#include "searches/algorithm_registry.h"
#include "searches/loaded_maps.h"
#include "searches/pack_files.h"
#include "searches/search_runner.h"
#include "test_part.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iomanip>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace forevertas;

struct Kind {
    std::string name;
    OptionConfiguration target;
    std::string condition;
    std::vector<OptionConfiguration> passes;
    OptionConfiguration algorithm;
    bool wallClock = false;   // its result depends on when it ran
};

struct Outcome {
    std::optional<SearchResult> result;
    std::string error;
    double seconds = 0.0;
};

template <typename Registration>
OptionConfiguration With(const Registration *registration, const OptionSettings &changes) {
    if (registration == nullptr) throw std::runtime_error("an option is not registered");
    OptionConfiguration made{registration->id, registration->defaultSettings};
    for (const auto &[key, value] : changes) made.settings[key] = value;
    return made;
}
OptionConfiguration Target(const char *id, const OptionSettings &changes = {}) {
    return With(FindEvaluationTarget(id), changes);
}

Outcome Run(const SearchRequest &base, const Kind &kind, const std::string &engine, std::uint64_t attempts,
            const ConditionTriggers &triggers, std::uint32_t batch = 256u,
            const std::function<void(const SearchProgress &)> &progress = {}) {
    Outcome outcome;
    const auto started = std::chrono::steady_clock::now();
    try {
        SearchRequest request = base;
        request.backend = engine == "cuda" ? PhysicsBackend::Cuda
                : engine == "hip"           ? PhysicsBackend::Hip
                : engine == "multi"         ? PhysicsBackend::MultiThreadedCpu
                                            : PhysicsBackend::OptimizedCpu;
        request.parallelSampleCount = IsGpuBackend(request.backend) ? batch : engine == "cpu" ? 1u : 2u;
        request.evaluationTarget = kind.target;
        request.modifiers = kind.passes;
        request.searchAlgorithm = kind.algorithm;
        if (!kind.condition.empty()) {
            ConditionCompileResult compiled = CompileConditionScript(kind.condition, {}, triggers);
            if (!compiled.program) throw std::runtime_error("condition: " + compiled.error.value_or("?"));
            request.condition = std::move(compiled.program);
        }
        SearchRunControl control;
        control.iterationLimit = attempts;
        control.sampleBestTimeline = false;
        control.sampleImprovementTimelines = false;
        if (progress) {
            control.progressChanged = progress;
            control.reuseLoadedSandbox = true;
        }
        outcome.result = RunSearch(request, &control);
        if (IsGpuBackend(request.backend) && outcome.result->deviceBatches == 0u)
            outcome.error = "the graphics card simulated nothing";
    } catch (const std::exception &error) {
        outcome.error = error.what();
    }
    outcome.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return outcome;
}

// The seconds each stage of a search took, in the order they came.
std::string Parts(const SearchRequest &base, const Kind &kind, const std::string &engine, std::uint64_t attempts,
                  const ConditionTriggers &triggers, std::uint32_t batch, std::optional<SearchResult> *result) {
    using Clock = std::chrono::steady_clock;
    static const char *const names[] = {"packs", "file", "engine", "map", "restore", "inputs", "prepare", "base run", "calibration", "attempts",
                                        "final setup", "final run", "exact rebuild", "group", "group search", "card memory"};
    std::string text;
    const auto started = Clock::now();
    auto last = started;
    const char *stage = "before";
    std::optional<double> first;
    const auto close = [&] {
        const auto now = Clock::now();
        const double seconds = std::chrono::duration<double>(now - last).count();
        char part[80];
        std::snprintf(part, sizeof part, "%s%s %.2f", text.empty() ? "" : ", ", stage, seconds);
        if (seconds >= 0.005) text += part;
        last = now;
    };
    const Outcome outcome = Run(base, kind, engine, attempts, triggers, batch, [&](const SearchProgress &progress) {
        const char *const next = names[static_cast<std::size_t>(progress.stage)];
        if (std::string(next) != stage) close(), stage = next;
        if (progress.stage == SearchProgressStage::Mutations && progress.completedWork != 0u && !first)
            first = std::chrono::duration<double>(Clock::now() - started).count();
    });
    close();
    if (outcome.error.empty()) *result = outcome.result;
    char total[80];
    std::snprintf(total, sizeof total, "%.2f s, first attempts after %.2f s: ", outcome.seconds, first.value_or(outcome.seconds));
    return total + text + (outcome.error.empty() ? "" : " FAILED: " + outcome.error);
}

// The map as a race view holds it, for the searches to copy.
void ShowInRaceView(const SearchRequest &base) {
    using namespace forevervalidator;
    using namespace forevervalidator::experimental;
    const auto need = [](auto made) {
        if (!made) throw std::runtime_error("the race view's map");
        return std::move(made).Value();
    };
    const ReplayIdentity identity{base.replayPath};
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    options.tickDurationMs = 10u;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = base.simulationHorizonMs;
    const auto file = std::make_shared<const AssetBytes>(need(forevertas::ReadReplayFileUtf8(base.replayPath, identity)));
    const auto shown = std::make_shared<PhysicsSandbox>(
            need(CreatePhysicsSandbox(need(OpenSearchPacks(base.packDirectory)), options)));
    need(shown->LoadScenario({file->data(), file->size()}, identity));
    SetLoadedMapCopier([file, shown](const std::string &, const std::string &, std::optional<std::uint32_t>)
                               -> std::optional<LoadedMapCopy> {
        auto copy = ClonePhysicsSandbox(*shown);
        if (!copy) return std::nullopt;
        return LoadedMapCopy{std::move(copy).Value(), file};
    });
}

struct Refusal {
    const char *kind;       // the start of its name
    const char *engines;    // "gpu ": every graphics card; names else
    const char *message;    // part of what the user is told
};
const std::vector<Refusal> &KnownRefusals() {
    static const std::vector<Refusal> refusals{
    };
    return refusals;
}
const Refusal *Known(const std::string &kind, const std::string &engine) {
    for (const Refusal &refusal : KnownRefusals()) {
        if (kind.rfind(refusal.kind, 0) == 0 &&
            (std::string(" ") + refusal.engines + " ").find(" " + engine + " ") != std::string::npos)
            return &refusal;
    }
    return nullptr;
}

std::string Number(double value) {
    char text[40];
    std::snprintf(text, sizeof text, "%.17g", value);
    return text;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 4) {
        std::cerr << "usage: forevertas-search-coverage-tests ENGINE PACKS REPLAY "
                     "[part=N/M] [only=TEXT] [attempts=N] [event=MS] [past-finish] [list] [speed=BATCH] [parts]\n";
        return 2;
    }
    const std::string engine = argv[1];
    tests::TestPart part;
    std::string only;
    std::uint64_t attempts = 64u;
    std::int64_t event = 0;
    bool list = false, parts = false, pastFinish = false;
    std::uint32_t speedBatch = 0u;
    for (int i = 4; i < argc; ++i) {
        const std::string option = argv[i];
        if (option == "list") list = true;
        else if (option == "parts") parts = true;
        else if (option == "past-finish") pastFinish = true;
        else if (option.rfind("speed=", 0) == 0) speedBatch = static_cast<std::uint32_t>(std::stoul(option.substr(6)));
        else if (option.rfind("only=", 0) == 0) only = option.substr(5);
        else if (option.rfind("attempts=", 0) == 0) attempts = std::stoull(option.substr(9));
        else if (option.rfind("event=", 0) == 0) event = std::stoll(option.substr(6));
        else if (const auto parsed = tests::ParsePart(option)) part = *parsed;
        else return std::cerr << "unknown option " << option << '\n', 2;
    }
    try {
        SearchRequest base{argv[2], argv[3]};
        InputScriptParseResult inputs = ParseInputScript(ExtractReplayInputScript(argv[2], argv[3]));
        if (!inputs) throw std::runtime_error(*inputs.error);
        base.baseInputCommands = inputs.commands;
        base.backend = PhysicsBackend::OptimizedCpu;

        // where the kinds look: the first checkpoint, else the finish
        const auto baseline = [&](const OptionConfiguration &target, std::int64_t horizonMs) {
            SearchRequest request = base;
            request.evaluationTarget = target;
            request.simulationHorizonMs = static_cast<std::uint32_t>(horizonMs);
            return EvaluateBaseline(request);
        };
        bool checkpoint = false;
        std::string slot = "-1";
        constexpr std::int64_t kLongest = 600000;
        if (pastFinish) {
            const auto finish = baseline(Target(kPreciseFinishTimeEvaluationId), kLongest);
            if (!finish) throw std::runtime_error("the replay does not finish");
            event = static_cast<std::int64_t>(finish->bestEvaluationTimeMs) / 10 * 10 + 130;
            if (const auto found = baseline(Target(kCheckpointTimeEvaluationId), kLongest))
                for (const auto &reached : found->bestState.acceptedCheckpointEvents) slot = std::to_string(reached.checkpointSlot);
        }
        if (event == 0) {
            if (const auto found = baseline(Target(kCheckpointTimeEvaluationId), kLongest)) {
                event = static_cast<std::int64_t>(found->bestEvaluationTimeMs);
                checkpoint = true;
                for (const auto &reached : found->bestState.acceptedCheckpointEvents) slot = std::to_string(reached.checkpointSlot);
            } else if (const auto finish = baseline(Target(kPreciseFinishTimeEvaluationId), kLongest)) {
                event = static_cast<std::int64_t>(finish->bestEvaluationTimeMs) / 10 * 10;
            } else {
                event = 3000;
            }
        }
        event = std::max<std::int64_t>(event / 10 * 10, 1000);
        const std::int64_t editFrom = std::max<std::int64_t>(100, event - 1200), editTo = event - 300;
        const std::int64_t from = event - 200, until = event + 200;
        base.simulationHorizonMs = static_cast<std::uint32_t>(event + 400);
        const auto position = [&](std::int64_t timeMs) {
            const std::string at = std::to_string(timeMs);
            const auto state = baseline(Target(kVelocityEvaluationId, {{"minTimeMs", at}, {"maxTimeMs", at}}), timeMs + 10);
            if (!state) throw std::runtime_error("no base run at " + at + " ms");
            return state->bestState.car.position;
        };
        const auto here = position(event), before = position(event - 100);
        const double heading = std::atan2(here.x - before.x, here.z - before.z) * 180.0 / 3.14159265358979323846;
        const std::string x = Number(here.x), y = Number(here.y), z = Number(here.z);
        std::cout << "section: edits " << editFrom << "-" << editTo << " ms, judged " << from << "-" << until
                  << " ms, around (" << here.x << ", " << here.y << ", " << here.z << ")"
                  << (checkpoint ? ", checkpoint" : ", no checkpoint") << '\n';

        const OptionSettings window{{"minTimeMs", std::to_string(from)}, {"maxTimeMs", std::to_string(until)}};
        const auto windowed = [&](const char *id, OptionSettings changes) {
            changes.insert(window.begin(), window.end());
            return Target(id, changes);
        };
        const auto pass = [&](const char *id, OptionSettings changes = {}) {
            changes.insert({{"minTimeMs", std::to_string(editFrom)}, {"maxTimeMs", std::to_string(editTo)}});
            return With(FindModifier(id), changes);
        };
        const OptionConfiguration basic = With(FindSearchAlgorithm(kBasicBruteForceSearchId), {{"autoPromoteBest", "false"}});
        const std::vector<OptionConfiguration> insertion{pass(kInputInsertionModifierId, {{"steerMinCount", "1"}})};
        const OptionConfiguration speed = windowed(kVelocityEvaluationId, {});
        ConditionTriggers triggers(5);
        triggers[0] = {ConditionTrigger::Kind::Box, "Box 1", here.x, here.y, here.z, 20.0, 20.0, 20.0};
        triggers[1].kind = ConditionTrigger::Kind::Shape;
        triggers[1].name = "Shape 1";
        triggers[1].x = here.x, triggers[1].y = here.y - 8.0, triggers[1].z = here.z;
        triggers[1].plane = 1, triggers[1].depth = 16.0;
        triggers[1].polygon = {{-9.0, -9.0}, {9.0, -9.0}, {0.0, 9.0}};
        triggers[2] = {ConditionTrigger::Kind::Pose, "Pose 1", here.x, here.y, here.z};
        triggers[3] = {ConditionTrigger::Kind::Box, "Box 2", here.x, here.y, here.z, 12.0, 14.0, 16.0, 30.0, 20.0, 10.0};
        triggers[4] = triggers[1];
        triggers[4].name = "Shape 2";
        triggers[4].polygon.clear();
        for (int corner = 0; corner < 256; ++corner)
            triggers[4].polygon.push_back({9.0 * std::cos(corner * 0.02454369260617026), 9.0 * std::sin(corner * 0.02454369260617026)});
        const std::string encoded = EncodeConditionTriggers(triggers);

        std::vector<Kind> kinds;
        const auto target = [&](const std::string &name, OptionConfiguration configuration, std::string condition = {}) {
            kinds.push_back({"target " + name, std::move(configuration), std::move(condition), insertion, basic});
        };
        const auto custom = [&](const std::string &script) {
            return windowed(kScriptedTargetEvaluationId, {{"script", script}, {"triggers", encoded}});
        };
        target("speed", speed);
        target("speed, along a direction", windowed(kVelocityEvaluationId, {{"mode", "projected"}, {"directionX", Number(here.x - before.x)},
                                                                          {"directionZ", Number(here.z - before.z)}}));
        target("speed, aligned", windowed(kVelocityEvaluationId, {{"alignmentEnabled", "true"}, {"directionX", Number(here.x - before.x)},
                                                                   {"directionZ", Number(here.z - before.z)}, {"minAlignmentPercent", "50"}}));
        target("speed, towards a point", windowed(kVelocityEvaluationId, {{"directionMode", "point"}, {"x", x}, {"y", y}, {"z", z},
                                                                           {"alignmentEnabled", "true"}}));
        target("speed, held", windowed(kVelocityEvaluationId, {{"holdTicks", "5"}, {"holdDropPercent", "5"}}));
        target("finish time", Target(kPreciseFinishTimeEvaluationId));
        target("checkpoint time", Target(kCheckpointTimeEvaluationId));
        target("distance, straight", windowed(kDistanceTargetEvaluationId, {}));
        // (one checkpoint: the ways to any of them take the graphics cards seconds each to find)
        target("distance, around walls", windowed(kDistanceTargetEvaluationId, {{"route", "around"}, {"checkpointSlot", slot}}));
        const OptionSettings box{{"centerX", x}, {"centerY", y}, {"centerZ", z}};
        const auto boxMeasure = [&](const char *measure) {
            OptionSettings settings = box;
            settings["measure"] = measure;
            return Target(kVolumeEntryEvaluationId, settings);
        };
        target("box, entry time", boxMeasure("time"));
        target("box, entry speed", boxMeasure("speed"));
        for (const char *measure : {"time", "speed"}) {
            OptionConfiguration turned = boxMeasure(measure);
            turned.settings["yawDegrees"] = "30", turned.settings["pitchDegrees"] = "20", turned.settings["rollDegrees"] = "10";
            target(std::string("box, turned, entry ") + measure, turned);
        }
        const auto shape = [&](const char *measure, const std::string &polygon) {
            return Target(kCustomVolumeEntryEvaluationId, {{"originX", x}, {"originY", Number(here.y - 4.0)}, {"originZ", z},
                                                           {"depth", "8"}, {"polygon", polygon}, {"measure", measure}});
        };
        const std::string triangle = "-5,-5;5,-5;0,5";
        std::string circle;
        for (int corner = 0; corner < 256; ++corner) {
            char point[64];
            std::snprintf(point, sizeof point, "%s%.4f,%.4f", corner == 0 ? "" : ";", 6.0 * std::cos(corner * 0.02454369260617026),
                          6.0 * std::sin(corner * 0.02454369260617026));
            circle += point;
        }
        target("shape, entry time", shape("time", triangle));
        target("shape, entry speed", shape("speed", triangle));
        target("shape, 256 corners", shape("time", circle));
        char gate[160];
        std::snprintf(gate, sizeof gate, "x=%.4f,y=%.4f,z=%.4f,dir=%.4f,hw=8", here.x, here.y, here.z, heading);
        target("gates, soft", Target(kGateEntryEvaluationId, {{"gates", gate}}));
        target("gates, hard", Target(kGateEntryEvaluationId, {{"gates", gate}, {"soft", "false"}}));
        target("point", windowed(kPointTargetEvaluationId, {{"x", x}, {"y", y}, {"z", z}}));
        target("pose", windowed(kPoseTargetEvaluationId, {{"x", x}, {"y", y}, {"z", z}, {"yawDegrees", Number(heading)}}));
        for (const char *mode : {"speed", "time"})
            target(std::string("pose, then ") + mode,
                   windowed(kPoseTargetEvaluationId, {{"x", x}, {"y", y}, {"z", z}, {"yawDegrees", Number(heading)},
                                                      {"secondaryEnabled", "true"}, {"secondaryMode", mode}, {"poseTolerance", "5"}}));
        for (const char *goal : {"earliest", "latest"})
            target(std::string("time, ") + goal, windowed(kTimeEvaluationId, {{"goal", goal}}), "inside(box1)");
        target("stunt points", Target(kStuntPointsEvaluationId, {{"targetTimeMs", std::to_string(until)}}));
        target("custom", custom("max car.speed"));
        target("custom, three lines", custom("target 1 car.wheels.frontleft.groundcontact\nmin distance(car.position, (" +
                                             x + ", " + y + ", " + z + "))\nmax car.speed"));
        target("custom, box and shape", custom("min distance(car.position, box1) + distance(car.position, shape1)"));
        target("custom, entry", custom("max first(entry_speed(box1) > 0) * entry_speed(box1)"));
        target("custom, turned box", custom("max first(entry_speed(box2) > 0) * entry_speed(box2) - distance(car.position, box2)"));
        target("custom, latest ticks", custom("max sum_ticks(8, car.speed)"));
        target("custom, car to checkpoint", custom("min distance(car, checkpoint)"));
        target("custom, car to finish", custom("min distance(car, finish)"));
        target("custom, stunt points", custom("max car.points"));

        const auto condition = [&](const std::string &name, std::string script, bool wallClock = false) {
            kinds.push_back({"condition " + name, speed, std::move(script), insertion, basic, wallClock});
        };
        const std::string first = Number((event - 100) / 1000.0), last = Number((event + 100) / 1000.0);
        condition("speed", "car.speed > 1");
        condition("box, shape, pose", "inside(box1) or distance(car.position, shape1) < 5 or distance(car.position, pose1) < 5");
        condition("turned box", "inside(box2)");
        condition("wheels", "car.wheels.backleft.groundcontact = 1 or car.wheels.backright.surface >= 0");
        condition("previous tick", "car.prev.gear <= car.gear or car.prev.wheels.frontleft.groundcontact = 1");
        condition("drivetrain", "car.rpm > 0 or car.turbo_type = 0 or car.burnout = 1");
        condition("angular rates", "car.velocity.localpitch < 100 and car.velocity.localroll < 100");
        condition("inputs", "input.steer >= -65536 and input.accelerate >= 0");
        condition("race", "car.cps >= 0 and car.laps < 100 and race.time > 0 and map.cps >= 0");
        condition("latest ticks", "ticks_at_least(3, 5, car.speed > 1) and max_ticks(4, car.speed) > 1 and ticks_ago(2, car.speed) > 0");
        condition("attempt number", "iterations < 40");
        condition("always", "always " + first + "-" + last + ": car.speed > 1");
        condition("once", "once " + first + "-" + last + ": inside(box1)");
        condition("last improvement's car", "car.speed > last_improvement.speed - 100");
        condition("search clock", "time_since(last_improvement.time) >= 0", true);
        condition("car to checkpoint", "distance(car, checkpoint) < 1000");
        condition("wheel shape", "distance(car.wheels.frontleft.geometry, (" + x + ", " + y + ", " + z + ")) < 1000");
        condition("stunt points", "car.points >= 0");
        // (every kind of target that a condition is read for only where it would count; the car keeps to it on some ticks)
        const std::string someTicks = "abs(race.time * 50 - round(race.time * 50)) < 0.1";   // (every other)
        target("speed along a direction with a condition", windowed(kVelocityEvaluationId, {{"mode", "projected"}, {"directionX", Number(here.x - before.x)},
                                                                                           {"directionZ", Number(here.z - before.z)}}), someTicks);
        target("speed, held, with a condition", windowed(kVelocityEvaluationId, {{"holdTicks", "5"}, {"holdDropPercent", "5"}}), someTicks);
        target("point with a condition", windowed(kPointTargetEvaluationId, {{"x", x}, {"y", y}, {"z", z}}), someTicks);
        target("pose with a condition", windowed(kPoseTargetEvaluationId, {{"x", x}, {"y", y}, {"z", z}, {"yawDegrees", Number(heading)}}), someTicks);
        target("box, entry time with a condition", boxMeasure("time"), someTicks);
        target("box, entry speed with a condition", boxMeasure("speed"), someTicks);
        target("shape, entry time with a condition", shape("time", triangle), someTicks);
        target("shape, entry speed with a condition", shape("speed", triangle), someTicks);
        target("stunt points with a condition", Target(kStuntPointsEvaluationId, {{"targetTimeMs", std::to_string(until)}}), someTicks);
        target("custom with a condition", custom("max car.speed"), someTicks);

        const auto passes = [&](const std::string &name, std::vector<OptionConfiguration> configured) {
            kinds.push_back({"passes " + name, speed, {}, std::move(configured), basic});
        };
        for (const ModifierRegistration &registration : ModifierRegistry())
            passes(registration.id, {pass(registration.id.c_str())});
        passes("added gas and brake", {pass(kInputInsertionModifierId, {{"accelerateEnabled", "true"}, {"brakeEnabled", "true"},
                                                                         {"steerMode", "absolute"}})});
        std::vector<OptionConfiguration> all;
        for (const ModifierRegistration &registration : ModifierRegistry()) all.push_back(pass(registration.id.c_str()));
        passes("all five", all);
        OptionConfiguration early = pass(kInputInsertionModifierId), late = early;
        early.settings["maxTimeMs"] = std::to_string(editFrom + 200);
        late.settings["minTimeMs"] = std::to_string(editTo - 200);
        passes("two windows", {early, late});

        const auto strategy = [&](const std::string &name, const char *id, const OptionSettings &settings) {
            kinds.push_back({"strategy " + name, speed, {}, insertion, With(FindSearchAlgorithm(id), settings)});
        };
        strategy("tree", kTreeSearchId, {});
        strategy("adaptive", kAdaptiveEscalationSearchId, {});
        strategy("build on best", kBasicBruteForceSearchId, {{"autoPromoteBest", "true"}});
        strategy("build on the best of 20", kBasicBruteForceSearchId, {{"autoPromoteBest", "true"}, {"collectAttempts", "20"}});

        std::string seventeen, ninth, longSum;
        for (int term = 0; term < 500; ++term) longSum += " + car.gear * 2";
        for (int line = 0; line < 17; ++line) seventeen += "target " + std::to_string(line) + " car.gear\n";
        target("custom, 16 lines", custom(seventeen.substr(0, seventeen.rfind("target"))));
        target("custom, 17 lines", custom(seventeen));
        // (sixteen lines that never differ: what comes after them decides)
        std::string even;
        for (int line = 0; line < 16; ++line) even += "max car.speed * 0 + " + std::to_string(line) + "\n";
        target("custom, the 17th line decides", custom(even + "max car.speed\n"));
        std::string many = even;
        for (int line = 16; line < 300; ++line) many += "max car.speed * " + std::to_string(line) + "\n";
        target("custom, 300 lines", custom(many));
        target("custom, 40 lines that look back", custom(even + "max max_ticks(20, car.speed)\n" + many.substr(even.size(), many.find("max car.speed * 40") - even.size())));
        for (const char *value : {"gear", "rpm", "turning_rate", "turbo_type", "turbo_boost_factor", "burnout_phase", "cps", "completed_laps", "sliding"})
            ninth += std::string(ninth.empty() ? "" : "\n") + "car.prev." + value + " >= -1000";
        for (const char *wheel : {"frontleft", "frontright", "backleft", "backright"})
            for (const char *value : {"groundcontact", "surface", "is_sliding"})
                ninth += std::string("\ncar.prev.wheels.") + wheel + "." + value + " >= -1000";
        condition("21 previous values", ninth);
        target("custom, distance to a shape of 256 corners", custom("min distance(car.position, shape2)"));
        target("custom, 1500 operations", custom("max car.speed" + longSum));

        // Every value there is, sixteen to a search: as the lines of a target
        // (the best's are compared with the processor's one by one) and in a
        // condition that every tick meets.
        std::vector<std::string> lines, rules, ofLastImprovement;
        for (const ConditionSymbol &symbol : ConditionSymbols()) {
            if (symbol.telemetryOnly || symbol.stuntPoints || symbol.constant) continue;
            const bool place = symbol.type == "vector" || symbol.type == "geometry";
            const std::string value = place ? "distance(" + symbol.name + ", (1, 2, 3))" : symbol.name;
            if (!symbol.conditionsOnly) lines.push_back((place ? "min " : "max ") + value);
            (symbol.lastImprovement ? ofLastImprovement : rules).push_back(value + " >= -1000000000");
        }
        const auto each = [](const std::vector<std::string> &from, const auto &use) {
            for (std::size_t first = 0u; first < from.size(); first += 16u) {
                std::string text;
                for (std::size_t i = first; i < std::min(first + 16u, from.size()); ++i) text += from[i] + '\n';
                use("values from " + std::to_string(first + 1u), text);
            }
        };
        each(lines, [&](const std::string &name, const std::string &text) { target("custom, " + name, custom(text)); });
        each(rules, [&](const std::string &name, const std::string &text) { condition(name, text); });
        each(ofLastImprovement, [&](const std::string &name, const std::string &text) { condition("last improvement's " + name, text); });

        std::size_t number = 0u, ran = 0u, failed = 0u;
        for (const Kind &kind : kinds) {
            if (!only.empty() && kind.name.find(only) == std::string::npos) continue;
            if (!part.Has(number++)) continue;
            ++ran;
            if (parts) {
                std::optional<SearchResult> ended[3];
                SearchRequest shown = base;
                shown.simulationHorizonMs += 10u;   // (another one than those kept from the searches before)
                const char *const names[] = {"first", "again", "shown"};
                bool alike = true;
                for (int run = 0; run < 3; ++run) {
                    if (run == 2) ShowInRaceView(shown);
                    std::cout << engine << '\t' << kind.name << '\t' << names[run] << '\t'
                              << Parts(run == 2 ? shown : base, kind, engine, attempts, triggers,
                                       speedBatch != 0u ? speedBatch : 256u, &ended[run]);
                    alike = ended[0] && ended[run] && ended[run]->bestScore == ended[0]->bestScore &&
                            ended[run]->winningIterationIndex == ended[0]->winningIterationIndex &&
                            ended[run]->mutationImprovementCount == ended[0]->mutationImprovementCount;
                    std::cout << (alike ? "" : " DIFFERS from the first") << std::endl;
                    if (!alike) ++failed;
                }
                SetLoadedMapCopier({});
                continue;
            }
            const Outcome outcome = Run(base, kind, engine, attempts, triggers, speedBatch != 0u ? speedBatch : 256u);
            if (speedBatch != 0u) {
                if (!outcome.result) { ++failed; std::cout << "FAIL\t" << engine << '\t' << kind.name << '\t' << outcome.error << std::endl; continue; }
                const SearchResult &result = *outcome.result;
                const double searched = std::chrono::duration<double>(result.elapsed).count();
                std::cout << engine << '\t' << kind.name << '\t' << std::fixed << std::setprecision(2) << outcome.seconds << " s, searched "
                          << searched << " s\t" << std::setprecision(0) << static_cast<double>(result.iterations) / searched
                          << std::defaultfloat << " attempts/s, " << result.iterations << " attempts in " << result.deviceBatches
                          << " batches, " << result.mutationImprovementCount << " improvements, best " << Number(result.bestScore) << std::endl;
                continue;
            }
            std::string verdict;
            bool ok = true;
            const Refusal *const known = Known(kind.name, engine);
            const Outcome reference = engine == "cpu" ? outcome : Run(base, kind, "cpu", attempts, triggers);
            if (!outcome.error.empty()) {
                verdict = "refused: " + outcome.error;
                ok = !reference.error.empty() ? true : known != nullptr && outcome.error.find(known->message) != std::string::npos;
                if (!reference.error.empty()) verdict += engine == "cpu" ? "" : " (the CPU too)";
            } else {
                const SearchResult &result = *outcome.result;
                verdict = "runs: " + std::to_string(result.iterations) + " attempts, best " + Number(result.bestScore) + " at " +
                          Number(result.bestEvaluationTimeMs) + " ms, attempt " +
                          (result.winningIterationIndex ? std::to_string(*result.winningIterationIndex) : "base") + ", " +
                          std::to_string(result.mutationImprovementCount) + " improvements, " + result.bestEvaluationDescription.substr(0u, 120u);
                if (known != nullptr) {
                    verdict += " (listed as refused: take it off KnownRefusals)";
                    ok = false;
                } else if (!reference.error.empty()) {
                    verdict += " (the CPU refuses: " + reference.error + ")";
                    ok = false;
                } else if (!kind.wallClock && kind.name.rfind("strategy", 0) != 0) {
                    const SearchResult &cpu = *reference.result;
                    if (cpu.bestScore != result.bestScore || cpu.bestEvaluationTimeMs != result.bestEvaluationTimeMs ||
                        cpu.winningIterationIndex != result.winningIterationIndex || cpu.iterations != result.iterations) {
                        verdict += " DIFFERS from the CPU: " + std::to_string(cpu.iterations) + " attempts, best " +
                                   Number(cpu.bestScore) + " at " + Number(cpu.bestEvaluationTimeMs) + " ms, attempt " +
                                   (cpu.winningIterationIndex ? std::to_string(*cpu.winningIterationIndex) : "base");
                        ok = false;
                    }
                }
                // (every way to search too: nothing counts that came after the finish, but in the window's first tick, and stunt points have but one)
                const auto &reached = result.bestState.acceptedCheckpointEvents;
                if (ok && pastFinish && kind.target.id != kStuntPointsEvaluationId && result.bestState.raceCompleted && result.bestEvaluationTimeMs > static_cast<double>(from) &&
                    std::none_of(reached.begin(), reached.end(), [](const auto &taken) { return taken.finish; })) {
                    verdict += " AFTER THE FINISH";
                    ok = false;
                }
                // (without a condition the processor's searches skip the ticks that cannot improve on the best: the
                // same result with one that always holds, where they judge every tick)
                if (ok && engine == "cpu" && kind.condition.empty() && !kind.wallClock && kind.name.rfind("target", 0) == 0) {
                    Kind every = kind;
                    every.condition = "race.time >= 0";
                    const Outcome judged = Run(base, every, engine, attempts, triggers);
                    if (!judged.error.empty() || judged.result->bestScore != result.bestScore ||
                        judged.result->winningIterationIndex != result.winningIterationIndex) {
                        verdict += " DIFFERS from every tick judged: " +
                                   (judged.error.empty() ? "best " + Number(judged.result->bestScore) + ", attempt " +
                                            (judged.result->winningIterationIndex ? std::to_string(*judged.result->winningIterationIndex) : "base")
                                                         : judged.error);
                        ok = false;
                    }
                }
            }
            std::replace(verdict.begin(), verdict.end(), '\n', ' ');
            if (!ok) ++failed;
            std::cout << (ok ? "ok\t" : "FAIL\t") << engine << '\t' << kind.name << '\t' << std::fixed << std::setprecision(2)
                      << outcome.seconds << std::defaultfloat << " s\t" << verdict << std::endl;
        }
        std::cout << ran << " kinds, " << failed << " not as expected\n";
        return list || failed == 0u ? 0 : 1;
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
