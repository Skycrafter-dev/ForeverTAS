// Several checkpoints, and the finish with them, in one tick: maps made for it
// out of a replay's, with copies of its first checkpoint in the same place.
// The checkpoint and distance targets have to find each of them, by its number
// in the lap, its lap, its place on the map and its number in the race, on a
// graphics card as on the exact CPU: every attempt of small searches. And an
// attempt is over with its finish for every target, though the car rolls on.
//
// PACKS REPLAY cuda|hip|events [three|four|nine|finish|laps|respawn]: a replay with a checkpoint block, and a map that can be written
// (events: what the CPU takes).
#include "conditions/condition_program.h"
#include "evaluators/checkpoint_time_evaluator.h"
#include "evaluators/distance_target_evaluator.h"
#include "evaluators/point_target_evaluator.h"
#include "evaluators/velocity_evaluator.h"
#include "mutations/input_deletion_mutator.h"
#include "mutations/random_steering_mutator.h"
#include "mutations/replay_input_script.h"
#include "replay_file_io.h"
#include "searches/search_runner.h"

#include <forevervalidator/experimental/challenge_content.h>
#include <forevervalidator/native.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace forevertas;
using namespace forevervalidator;
using namespace forevervalidator::experimental;

template <typename Result>
auto Require(Result result) {
    if (!result) throw std::runtime_error(result.Error().diagnostic);
    return std::move(result).Value();
}

using Events = std::vector<PhysicsSandboxAcceptedCheckpointEvent>;

struct Race {
    std::string name, path;
    std::vector<ParsedInputCommand> inputs, braked;
    std::uint32_t horizonMs = 0u;
    Events events;
    decltype(PhysicsSandboxStateView{}.car.position) beyond{};   // where the car is long after its finish
};

// Copies of the first checkpoint block: in its place, or where the finish is.
std::string WriteMap(const ChallengeContent &map, const std::filesystem::path &folder, const std::string &name,
                     std::size_t copies, bool atFinish, std::uint32_t laps) {
    ChallengeContent made = map;
    const auto find = [&](const char *word) {
        // (the last: a replay's map may begin with others that the drive does not come to)
        for (auto block = map.blocks.rbegin(); block != map.blocks.rend(); ++block) {
            if (block->name.find(word) != std::string::npos) return *block;
        }
        throw std::runtime_error(std::string("the map has no block with the name ") + word);
    };
    ChallengeBlock checkpoint = find("Checkpoint");
    if (atFinish) {
        const ChallengeBlock finish = find("Finish");
        checkpoint.x = finish.x, checkpoint.y = finish.y, checkpoint.z = finish.z;
        checkpoint.direction = finish.direction, checkpoint.placement = finish.placement;
    }
    for (std::size_t n = 0u; n < copies; ++n) made.blocks.push_back(checkpoint);
    if (laps != 0u) made.isLapRace = true, made.lapCount = laps;
    const AssetBytes bytes = WriteChallengeGbx(made);
    if (bytes.empty()) throw std::runtime_error("the map cannot be written");
    const std::filesystem::path path = folder / (name + ".Challenge.Gbx");
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    return path.string();
}

void Drive(const std::string &packs, Race &race) {
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::Reference;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = race.horizonMs;
    PhysicsSandbox sandbox = Require(CreatePhysicsSandbox(Require(OpenInstalledPackDirectory(packs)), options));
    const AssetBytes bytes = Require(ReadReplayFileUtf8(race.path));
    Require(sandbox.LoadScenario({bytes.data(), bytes.size()}, ReplayIdentity{race.path}));
    const InputScriptBaselineResult base = BuildInputScriptBaseline(Require(sandbox.ReadInputs()), race.inputs, kSearchTickDurationMs);
    if (!base) throw std::runtime_error(*base.error);
    Require(sandbox.ReplaceInputs(base.events));
    bool finished = false;
    for (std::uint32_t ms = 0u; ms + 10u <= race.horizonMs; ms += 10u) {
        const PhysicsSandboxStateView state = Require(sandbox.AdvanceTicks(1u));
        if (!finished) race.events.insert(race.events.end(), state.acceptedCheckpointEvents.begin(), state.acceptedCheckpointEvents.end());
        finished = state.raceCompleted;
        race.beyond = state.car.position;
    }
}

struct Asked {
    std::string name;
    OptionConfiguration target;
    std::string condition;
};

// The event with its place on the map, by either target; with another place;
// and by its number in the race too.
std::vector<Asked> Questions(const Race &race, const PhysicsSandboxAcceptedCheckpointEvent &event) {
    const auto with = [&](const char *id, OptionSettings settings, std::uint32_t slot, bool number) {
        settings["eventType"] = event.finish ? "finish" : "checkpoint";
        settings["checkpointIndex"] = std::to_string(event.checkpointIndex + 1u);
        if (event.finish) settings["checkpointIndex"] = "1";
        settings["lap"] = std::to_string(event.lap);
        // (the distance to a finish asks for no place)
        settings["checkpointSlot"] = event.finish && id == std::string(kDistanceTargetEvaluationId) ? "-1" : std::to_string(slot);
        if (number) settings["eventIndex"] = std::to_string(event.eventIndex);
        if (settings.count("maxTimeMs") != 0u) settings["maxTimeMs"] = std::to_string(race.horizonMs);
        return OptionConfiguration{id, settings};
    };
    const std::string at = "lap " + std::to_string(event.lap) + (event.finish ? " finish" : " checkpoint " + std::to_string(event.checkpointIndex + 1u)) +
            " at " + std::to_string(event.checkpointSlot);
    const std::uint32_t another = event.checkpointSlot == 0u ? 1u : event.checkpointSlot - 1u;
    return {{at + ", time", with(kCheckpointTimeEvaluationId, DefaultCheckpointTimeOptionSettings(), event.checkpointSlot, false), {}},
            {at + ", time and number", with(kCheckpointTimeEvaluationId, DefaultCheckpointTimeOptionSettings(), event.checkpointSlot, true), {}},
            {at + ", time, another place", with(kCheckpointTimeEvaluationId, DefaultCheckpointTimeOptionSettings(), another, false), {}},
            {at + ", distance", with(kDistanceTargetEvaluationId, DefaultDistanceTargetOptionSettings(), event.checkpointSlot, false), {}}};
}

// What would be better after the finish than before it.
std::vector<Asked> QuestionsBeyond(const Race &race) {
    OptionSettings point = DefaultPointTargetOptionSettings(), speed = DefaultVelocityOptionSettings();
    point["x"] = std::to_string(race.beyond.x), point["y"] = std::to_string(race.beyond.y), point["z"] = std::to_string(race.beyond.z);
    point["maxTimeMs"] = speed["maxTimeMs"] = std::to_string(race.horizonMs);
    return {{"a point beyond the finish", {kPointTargetEvaluationId, point}, {}},
            {"a point beyond the finish, with a condition", {kPointTargetEvaluationId, point}, "car.speed > 1"},
            {"speed", {kVelocityEvaluationId, speed}, {}},
            {"speed, with a condition", {kVelocityEvaluationId, speed}, "car.speed > 1"}};
}

// What a search of so many attempts finds, from inputs that brake too early to get there, which the attempts may take away.
std::string Search(const std::string &packs, const Race &race, const Asked &question, PhysicsBackend backend,
                   std::uint32_t seed, std::uint32_t attempts) {
    SearchRequest request{packs, race.path};
    request.backend = backend;
    request.parallelSampleCount = backend == PhysicsBackend::OptimizedCpu ? 1u : attempts;
    request.simulationHorizonMs = race.horizonMs;
    request.baseInputCommands = race.braked;
    OptionSettings removed = DefaultInputDeletionSettings(), steered = DefaultRandomSteeringOptionSettings();
    removed["minTimeMs"] = "2900", removed["maxTimeMs"] = "3100", removed["brakeEnabled"] = "true", removed["steerEnabled"] = "false";
    steered["minTimeMs"] = "3200", steered["maxTimeMs"] = "4600";
    removed["seed"] = std::to_string(seed), steered["seed"] = std::to_string(seed + 1000u);
    request.modifiers = {{kInputDeletionModifierId, removed}, {kRandomSteeringModifierId, steered}};
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    request.evaluationTarget = question.target;
    request.condition = CompileConditionScript(question.condition).program;
    SearchRunControl control;
    control.sampleBestTimeline = false;
    control.reuseLoadedSandbox = true;
    control.iterationLimit = attempts;
    try {
        const SearchResult result = RunSearch(request, &control);
        char text[160];
        int length = std::snprintf(text, sizeof text, "%.17g by %lld", result.bestScore,
                                   result.winningIterationIndex ? static_cast<long long>(*result.winningIterationIndex) : -1ll);
        // (how often a distance improves within one attempt is told by the CPU alone)
        if (question.target.id == kCheckpointTimeEvaluationId)
            std::snprintf(text + length, sizeof text - length, ", %llu improvements", static_cast<unsigned long long>(result.mutationImprovementCount));
        return text;
    } catch (const std::runtime_error &error) {
        const std::string text = error.what();
        return "none: " + text.substr(0u, text.find('\n'));
    }
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 4 && argc != 5) return 2;
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "forevertas-checkpoint-slots";
    try {
        std::filesystem::create_directories(folder);
        const std::string packs = argv[1], replay = argv[2];
        const AssetBytes bytes = Require(ReadReplayFileUtf8(replay));
        auto read = ReadScenarioContent({bytes.data(), bytes.size()});
        if (!read) {
            std::cout << "skipped: " << read.Error().diagnostic << std::endl;
            return 77;
        }
        const ScenarioContent content = std::move(read).Value();
        const std::string engine = argv[3];
        const PhysicsBackend card = engine == "hip" ? PhysicsBackend::Hip : PhysicsBackend::Cuda;
        const std::string script = ExtractReplayInputScript(packs, replay) + "\n6.40 rel left\n";
        struct Made {
            const char *name;
            std::size_t copies;
            bool atFinish;
            std::uint32_t laps;
            bool respawns;
            std::size_t least;   // events in one tick
        };
        std::size_t asked = 0u, reached = 0u, different = 0u;
        for (const Made &made : {Made{"three", 2u, false, 0u, false, 3u}, Made{"four", 3u, false, 0u, false, 4u},
                                 Made{"nine", 8u, false, 0u, false, 9u}, Made{"finish", 4u, true, 0u, false, 5u},
                                 Made{"laps", 3u, true, 2u, false, 7u}, Made{"respawn", 3u, true, 2u, true, 4u}}) {
            if (argc == 5 && std::string(argv[4]) != made.name) continue;
            Race race{made.name, WriteMap(content.challenge, folder, made.name, made.copies, made.atFinish, made.laps), {}, {},
                      made.respawns ? 14000u : 9000u, {}};
            const std::string respawn = made.respawns ? "5.80 press enter\n" : "";
            const InputScriptParseResult parsed = ParseInputScript(script + respawn);
            if (!parsed) throw std::runtime_error(*parsed.error);
            race.inputs = parsed.commands;
            race.braked = ParseInputScript(script + "3.00 press down\n4.00 rel down\n" + respawn).commands;
            Drive(packs, race);
            std::size_t together = 0u;
            for (const auto &event : race.events) {
                together = std::max<std::size_t>(together, std::count_if(race.events.begin(), race.events.end(), [&](const auto &other) { return other.timeMs == event.timeMs; }));
            }
            std::cout << race.name << ": " << race.events.size() << " events, " << together << " in one tick" << std::endl;
            if (together < made.least) {   // (the map or the drive does not lend itself to it)
                std::cout << "skipped: fewer events in one tick than the map was made for" << std::endl;
                return 77;
            }
            if (engine == "events") {
                for (const auto &event : race.events) {
                    std::cout << "  " << event.timeMs << " ms: lap " << event.lap << (event.finish ? " finish" : " checkpoint ") << (event.finish ? "" : std::to_string(event.checkpointIndex + 1u))
                              << " at " << event.checkpointSlot << ", number " << event.eventIndex << '\n';
                }
                continue;
            }
            for (std::size_t n = 0u; n <= race.events.size(); ++n) {
                // (of many the first two, the middle one and the last two)
                if (race.events.size() > 8u && n > 1u && n != race.events.size() / 2u && n + 2u < race.events.size()) continue;
                for (const Asked &question : n == race.events.size() ? QuestionsBeyond(race) : Questions(race, race.events[n])) {
                    for (std::uint32_t seed = 1u; seed <= 3u; ++seed) {
                        const std::uint32_t attempts = seed == 3u ? 64u : 1u;
                        const std::string cpu = Search(packs, race, question, PhysicsBackend::OptimizedCpu, seed, attempts),
                                          gpu = Search(packs, race, question, card, seed, attempts);
                        ++asked;
                        reached += cpu.rfind("none", 0u) != 0u;
                        if (cpu == gpu) continue;
                        ++different;
                        std::cout << "  DIFFERENT: " << question.name << ", seed " << seed << ", " << attempts << " attempts: CPU " << cpu << "; card " << gpu << std::endl;
                    }
                }
            }
        }
        if (engine != "events") {
            std::cout << asked << " searches, " << reached << " with a result, " << different << " different" << std::endl;
            if (different != 0u || reached == 0u) return 1;
        }
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
