// The built-in target Entry time + speed, and the functions it is written with
// (first, entry_time, entry_speed): the entries it scores are those the Box or
// shape target finds on the same runs, made here. No map.
#include "conditions/condition_program.h"
#include "evaluators/built_in_targets.h"
#include "evaluators/custom_volume_entry_evaluator.h"
#include "evaluators/scripted_target_evaluator.h"
#include "evaluators/volume_entry_evaluator.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace forevertas;
using State = forevervalidator::experimental::PhysicsSandboxStateView;

void Check(bool okay, const std::string &why) {
    if (!okay) throw std::runtime_error(why);
}

// What the Box or shape target finds on the same frames: the first entry's
// time (ms) and speed.
struct Entry {
    double timeMs = 0.0, speed = 0.0;
};
std::optional<Entry> EntryOf(const ConditionTrigger &trigger, const std::vector<State> &frames) {
    const auto text = [](double value) {
        std::ostringstream out;
        out.precision(17);
        out << value;
        return out.str();
    };
    const bool box = trigger.kind == ConditionTrigger::Kind::Box;
    const auto run = [&](const char *measure) {
        OptionSettings settings = box ? DefaultVolumeEntryOptionSettings() : DefaultCustomVolumeEntryOptionSettings();
        settings["measure"] = measure;
        if (box) {
            settings["centerX"] = text(trigger.x), settings["centerY"] = text(trigger.y), settings["centerZ"] = text(trigger.z);
            settings["sizeX"] = text(trigger.sizeX), settings["sizeY"] = text(trigger.sizeY), settings["sizeZ"] = text(trigger.sizeZ);
            settings["yawDegrees"] = text(trigger.yawDegrees), settings["pitchDegrees"] = text(trigger.pitchDegrees);
            settings["rollDegrees"] = text(trigger.rollDegrees);
        } else {
            settings["originX"] = text(trigger.x), settings["originY"] = text(trigger.y), settings["originZ"] = text(trigger.z);
            settings["plane"] = trigger.plane == 0 ? "xy" : trigger.plane == 1 ? "xz" : "yz";
            settings["depth"] = text(trigger.depth);
            std::string polygon;
            for (const auto &corner : trigger.polygon)
                polygon += (polygon.empty() ? "" : ";") + text(corner.first) + "," + text(corner.second);
            settings["polygon"] = polygon;
        }
        const auto evaluator = box ? CreateVolumeEntryEvaluator(settings, 10u) : CreateCustomVolumeEntryEvaluator(settings, 10u);
        const auto session = evaluator->CreateSession();
        std::optional<EvaluationSample> found;
        for (std::size_t i = 1u; i < frames.size() && !found; ++i) found = session->Observe(frames[i - 1u], frames[i]);
        return found;
    };
    const auto time = run("time"), speed = run("speed");
    Check(time.has_value() == speed.has_value(), "the Box or shape target's measures disagree");
    return time ? std::optional<Entry>({time->timeMs, speed->score}) : std::nullopt;
}

std::optional<EvaluationSample> BestOf(const std::string &script, const std::vector<State> &frames, const ConditionTrigger &trigger,
                                       std::size_t rejected = 0u) {
    auto settings = DefaultScriptedTargetOptionSettings();
    settings["script"] = script;
    settings["triggers"] = EncodeConditionTriggers({trigger});
    const auto evaluator = CreateScriptedTargetEvaluator(settings, 10u);
    auto session = evaluator->CreateSession();
    std::optional<EvaluationSample> best;
    for (std::size_t i = 1u; i < frames.size(); ++i) {
        if (i == rejected) {
            session->ObserveRejectedTick(frames[i - 1u], frames[i]);
            continue;
        }
        if (i % 7u == 0u) session = session->Clone();
        const auto sample = session->Observe(frames[i - 1u], frames[i]);
        Check(sample.has_value(), "a tick got no score");
        best = sample;
    }
    return best;
}

void TestEntry() {
    const BuiltInTarget *const target = FindBuiltInTarget("Entry time + speed");
    Check(target != nullptr && target->kinds.size() == 1u && target->kinds.front().id == "entry_time_speed", "the entry target is there");
    const std::string script = SetScriptLet(target->kinds.front().script, "trigger", "zone");
    ConditionTrigger box;
    box.name = "Zone";
    box.sizeX = 4.0, box.sizeY = 3.0, box.sizeZ = 5.0;
    // a U: a car can cross its open middle without being in it
    ConditionTrigger turned = box;
    turned.x = 0.5, turned.y = -0.25;
    turned.yawDegrees = 30.0, turned.pitchDegrees = -20.0, turned.rollDegrees = 50.0;
    std::vector<ConditionTrigger> triggers{box, turned};
    for (int plane = 0; plane < 3; ++plane) {
        ConditionTrigger shape;
        shape.kind = ConditionTrigger::Kind::Shape;
        shape.name = "Zone";
        shape.plane = plane;
        shape.x = -1.5, shape.y = -1.0, shape.z = -2.0;
        shape.depth = 2.5;
        shape.polygon = {{0.0, 0.0}, {5.0, 0.0}, {5.0, 4.0}, {3.5, 4.0}, {3.5, 1.0}, {1.5, 1.0}, {1.5, 4.0}, {0.0, 4.0}};
        triggers.push_back(shape);
    }
    std::uint32_t random = 0x2545f49u;
    const auto draw = [&random](double low, double high) {
        random = random * 1664525u + 1013904223u;
        return low + (high - low) * static_cast<double>(random >> 8u) / 16777216.0;
    };
    int entered = 0, missed = 0;
    for (const ConditionTrigger &trigger : triggers) {
        const ConditionTriggers one{trigger};
        const auto distance = CompileScalarExpression("distance(car.position, zone)", {}, one);
        const auto single = CompileScalarExpression("distance(car.position, zone)", {}, one, true);
        Check(distance.program && single.program, "a distance does not compile");
        for (int run = 0; run < 400; ++run) {
            // broken lines around and through it, some of whose points are right on its faces
            std::vector<State> frames(12u);
            const double reach = run % 3 == 0 ? 4.0 : 9.0;
            for (std::size_t i = 0u; i < frames.size(); ++i) {
                State &state = frames[i];
                state.timeMs = 1000u + 10u * static_cast<std::uint32_t>(i);
                const auto place = [&] {
                    const double at = draw(-reach, reach);
                    return static_cast<float>(run % 5 == 0 ? std::round(at) : at);
                };
                state.car.position = {place(), place(), place()};
                state.car.linearSpeed = {static_cast<float>(draw(-60, 60)), static_cast<float>(draw(-9, 9)), static_cast<float>(draw(-60, 60))};
                const double far = distance.program->Evaluate(state, state, {}).value();
                Check(std::abs(single.program->Evaluate(state, state, {}).value() - far) <= 1e-9, "a shape's distance in one step differs");
            }
            const auto entry = EntryOf(trigger, frames);
            double nearest = 1e300;
            for (std::size_t i = 1u; i < frames.size(); ++i)
                nearest = std::min(nearest, distance.program->Evaluate(frames[i], frames[i], {}).value());
            (entry ? entered : missed) += 1;
            for (const char *weight : {"0", "0.3", "1"}) {
                const auto best = BestOf(SetScriptLet(script, "speed_weight", weight), frames, trigger);
                const double w = std::stod(weight);
                const double expected = entry ? 1.0 + (1.0 - w) / (1.0 + entry->timeMs / 1000.0) + w * entry->speed / (10.0 + entry->speed)
                                              : 1.0 / (1.0 + nearest);
                if (!best || std::abs(best->score - expected) > 1e-9)
                    throw std::runtime_error("run " + std::to_string(run) + " in kind " + std::to_string(trigger.plane) + " scored " +
                                             std::to_string(best ? best->score : -1.0) + ", not " + std::to_string(expected));
                Check(!entry || (best->score > 1.0 && best->timeMs == std::ceil(entry->timeMs / 10.0 - 1e-9) * 10.0) ||
                      std::abs(std::remainder(entry->timeMs, 10.0)) < 1e-6, "an entry is not scored on its own tick");
            }
        }
        auto settings = DefaultScriptedTargetOptionSettings();
        settings["script"] = script;
        settings["triggers"] = EncodeConditionTriggers(one);
        const auto error = ValidateScriptedTargetOptionSettings(settings, 10u);
        Check(!error, error.value_or(""));
        Check(ScriptedTargetTemporalPredicateCount(settings, 10u) == 1u && ScriptedTargetUsesTriggerZones(settings, 10u, true),
              "what the entry target reads is known");
    }
    std::cout << "entry time + speed: " << entered << " runs in, " << missed << " that miss, as the Box or shape target has them\n";
    Check(entered > 200 && missed > 200, "the runs do not cover both");

    // The largest shape still fits on a graphics card, its corners given once.
    ConditionTrigger round = triggers.back();
    round.polygon.clear();
    for (int i = 0; i < 256; ++i)
        round.polygon.emplace_back(9.0 * std::cos(i * 6.283185307179586 / 256.0), 9.0 * std::sin(i * 6.283185307179586 / 256.0));
    auto settings = DefaultScriptedTargetOptionSettings();
    settings["script"] = script;
    settings["triggers"] = EncodeConditionTriggers({round});
    const auto device = BuildCudaScriptedTargetEvaluator(settings, 10u);
    std::cout << "a 256-corner shape takes " << device.objectives.front().instructions.size() << " instructions\n";

    // In, out and in again: only the first entry counts, also when a rule refuses its tick.
    const auto along = [](std::initializer_list<double> places) {
        std::vector<State> frames;
        for (const double x : places) {
            State state{};
            state.timeMs = 10u * static_cast<std::uint32_t>(frames.size() + 1u);
            state.car.position.x = static_cast<float>(x);
            state.car.linearSpeed.x = 20.0f + 10.0f * static_cast<float>(frames.size());
            frames.push_back(state);
        }
        return frames;
    };
    const std::string fastest = SetScriptLet(script, "speed_weight", "1");
    const auto twice = along({-4, -3, 0, 5, 0, 5});
    const auto once = BestOf(fastest, twice, box);
    Check(once && once->timeMs == 30.0 && once->score < 1.8, "a faster second entry counted");
    const auto refused = BestOf(fastest, twice, box, 2u);
    Check(refused && refused->score <= 1.0, "an entry a rule refused moved to the next one");
    const auto inside = BestOf(fastest, along({0, 1, 0, 1}), box);
    Check(inside && inside->score == 1.0, "a car already inside entered");
    const auto leaves = BestOf(fastest, along({0, 5, 0}), box);
    Check(leaves && leaves->timeMs == 30.0 && leaves->score > 1.0, "a car that starts inside, leaves and comes back enters");

    // What the lines refuse, and where they can be.
    const auto refusal = [&](const std::string &line) {
        auto own = DefaultScriptedTargetOptionSettings();
        ConditionTrigger pose;
        pose.kind = ConditionTrigger::Kind::Pose;
        pose.name = "Pose 1";
        own["script"] = line;
        own["triggers"] = EncodeConditionTriggers({box, pose});
        return ValidateScriptedTargetOptionSettings(own, 10u).value_or("");
    };
    Check(refusal("max entry_speed(\"Zone\") + first(inside(zone) or car.y > 2)").empty(), "the functions work on their own");
    Check(refusal("let there = zone\nmin distance(car.position, there)").empty(), "a let can name a trigger");
    for (const char *line : {"max entry_time(pose1)", "max entry_time(elsewhere)", "max entry_time(zone", "max entry_time()",
                             "max first(car.y)", "max first(first(car.y > 1) > 0)", "max sum_ticks(2, first(car.y > 1))",
                             "max first(iterations > 2)", "max entry_time((zone)"})
        Check(!refusal(line).empty(), std::string("accepted: ") + line);
    for (const char *line : {"entry_time(zone) > 0", "entry_speed(zone) > 0", "first(car.y > 1) = 1"})
        Check(!CompileConditionScript(line, {}, {box}).program && !CompileTelemetryExpression(line, {}, {box}).program,
              std::string("a condition or the telemetry accepted: ") + line);
}
}  // namespace

int main() {
    try {
        TestEntry();
    } catch (const std::exception &error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
