// The Box target, turned or not, on a real drive: the ticks a search only
// counts (WorseTicks) never hold the entry, so it finds the same one as a
// search that looks at every tick.
#include "evaluators/evaluator_utils.h"
#include "evaluators/volume_entry_evaluator.h"
#include "mutations/input_event_formatter.h"
#include "mutations/replay_input_script.h"
#include "replay_file_io.h"

#include <forevervalidator/native.h>

#include <iostream>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace forevertas;
using namespace forevervalidator;
using namespace forevervalidator::experimental;

void Check(bool okay, const std::string &why) {
    if (!okay) throw std::runtime_error(why);
}

template<class Result>
auto Require(Result result) {
    if (!result) throw std::runtime_error(result.Error().diagnostic);
    return std::move(result).Value();
}

PhysicsSandbox Load(const char *packs, const char *path) {
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = 600000;
    auto sandbox = Require(CreatePhysicsSandbox(Require(OpenInstalledPackDirectory(packs)), options));
    ReplayIdentity identity{path};
    const auto bytes = Require(ReadReplayFileUtf8(path, identity));
    Require(sandbox.LoadReplay({bytes.data(), bytes.size()}, identity));
    const auto parsed = ParseInputScript(ExtractReplayInputScript(packs, path));
    Check(!parsed.error, "the replay's inputs do not parse");
    const auto inputs = BuildInputScriptBaseline(Require(sandbox.ReadInputs()), parsed.commands, 10);
    Check(!inputs.error, "the replay's inputs do not convert");
    Require(sandbox.ReplaceInputs(inputs.events));
    return sandbox;
}

void TestSkippedTicks(const char *packs, const char *path) {
    auto single = Load(packs, path);
    std::vector<PhysicsSandboxStateView> states;
    // the ticks before the race is over
    while (states.size() < 3000u) {
        states.push_back(Require(single.AdvanceTicks(1u)));
        if (!states.back().raceCompleted) continue;
        states.pop_back();
        break;
    }
    const std::size_t count = states.size();
    Check(count > 1000u, "the drive is short");
    auto sandbox = Load(packs, path);
    PhysicsSandboxTicks ticks;
    Require(sandbox.AdvanceTicks(static_cast<std::uint32_t>(count), ticks));
    Check(ticks.Size() == count, "the drive has not every tick");
    for (std::size_t i = 0u; i < count; ++i) {
        Vector3 position, speed;
        const auto &car = states[i].car.position;
        Check(ticks.ReadCar(i, position, speed), "the race is over at tick " + std::to_string(i));
        Check(position.x == car.x && position.y == car.y && position.z == car.z, "the two drives differ at tick " + std::to_string(i));
    }

    std::mt19937 random(12u);
    const auto draw = [&random](double low, double high) {
        return low + (high - low) * static_cast<double>(random()) / 4294967296.0;
    };
    for (const bool turned : {false, true}) {
        int entered = 0, missed = 0;
        std::size_t skipped = 0u, all = 0u;
        for (int run = 0; run < 300; ++run) {
            const auto &near = states[random() % count].car.position;
            OptionSettings settings = DefaultVolumeEntryOptionSettings();
            settings["measure"] = run % 2 == 0 ? "time" : "speed";
            settings["centerX"] = std::to_string(near.x + draw(-12.0, 12.0));
            settings["centerY"] = std::to_string(near.y + draw(-6.0, 6.0));
            settings["centerZ"] = std::to_string(near.z + draw(-12.0, 12.0));
            for (const char *size : {"sizeX", "sizeY", "sizeZ"}) settings[size] = std::to_string(draw(1.0, 20.0));
            if (turned)
                for (const char *angle : {"yawDegrees", "pitchDegrees", "rollDegrees"}) settings[angle] = std::to_string(draw(-180.0, 180.0));
            const auto evaluator = CreateVolumeEntryEvaluator(settings, 10u);

            const auto every = evaluator->CreateSession();
            std::optional<EvaluationSample> expected;
            for (std::size_t i = 1u; i < count && !expected; ++i) expected = every->Observe(states[i - 1u], states[i]);

            const auto skipping = evaluator->CreateSession();
            std::optional<EvaluationSample> found;
            for (std::size_t i = 1u; i < count && !found; ++i) {
                const std::size_t worse = skipping->WorseTicks(ticks, i, count, EvaluationSample{});
                skipped += worse, all += worse, i += worse;
                if (i == count) break;
                found = skipping->Observe(states[i - 1u], states[i]);
                ++all;
            }
            const std::string which = (turned ? "turned box " : "box ") + std::to_string(run);
            Check(found.has_value() == expected.has_value(), which + ": the skipped ticks held the entry");
            Check(!found || (found->score == expected->score && found->timeMs == expected->timeMs), which + ": a later entry was found");
            (found ? entered : missed) += 1;
        }
        std::cout << (turned ? "turned" : "straight") << " boxes: " << entered << " entered, " << missed << " missed, " << skipped
                  << " of " << all << " ticks skipped\n";
        Check(entered > 50 && missed > 50, "the boxes do not cover both");
        Check(skipped * 2u > all, "ticks far from a box are not skipped");
    }
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    try {
        TestSkippedTicks(argv[1], argv[2]);
    } catch (const std::exception &error) {
        std::cerr << "FAILED: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
