#include "evaluators/velocity_evaluator.h"
#include "mutations/input_deletion_mutator.h"
#include "mutations/modifier_utils.h"
#include "mutations/replay_input_script.h"
#include "test_part.h"
#include "replay_file_io.h"
#include "searches/basic_brute_force_search.h"
#include "searches/result_input_script.h"
#include "searches/search_runner.h"

#include <forevervalidator/native.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string_view>

namespace {
using namespace forevertas;
using namespace forevervalidator;
using namespace forevervalidator::experimental;

constexpr std::uint32_t kTick = 10u;
constexpr std::uint32_t kHorizon = 3000u;

void Check(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}

template <typename Result>
auto Take(Result result) {
    if (!result) throw std::runtime_error(result.Error().diagnostic);
    return std::move(result).Value();
}

class EquivalentDraw final : public InputMutator {
public:
    explicit EquivalentDraw(bool remove, bool steeringTimestamp = false)
        : remove_(remove), steeringTimestamp_(steeringTimestamp) {}

    MutationResult Mutate(const MutationRequest &request) const override {
        auto candidate = request.baselineInputs;
        if (remove_) {
            candidate.erase(std::remove_if(candidate.begin(), candidate.end(), [](const auto &event) {
                return event.timeMs == 2900 && event.action == SandboxInputAction::Brake;
            }), candidate.end());
        } else {
            candidate.push_back(steeringTimestamp_
                    ? AnalogEvent(2900, SandboxInputAction::Steer, 400)
                    : SwitchEvent(2900, SandboxInputAction::Brake, false));
            NormalizeMutableInputEvents(candidate, request.baselineInputs,
                                        request.tickDurationMs, request.mutableFromTimeMs);
        }
        Check(EffectiveInputChangeCount(request.baselineInputs, candidate) > 0u,
              "fixture did not create an equivalent, byte-different draw");
        return {std::move(candidate), 1u};
    }
    std::int64_t EarliestMutationTimeMs() const override { return 2900; }
    MutationTimeRange AffectedTimeRange() const override { return {2900, 2900}; }

private:
    bool remove_;
    bool steeringTimestamp_;
};

PhysicsSandbox FreshRace(const char *packs, const char *path, bool repeatBrake,
                         bool steeringAtZero = false) {
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    options.tickDurationMs = kTick;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = kHorizon;
    auto sandbox = Take(CreatePhysicsSandbox(Take(OpenInstalledPackDirectory(packs)), options));
    const ReplayIdentity identity{path};
    const auto bytes = Take(ReadReplayFileUtf8(path, identity));
    Take(sandbox.LoadScenario({bytes.data(), bytes.size()}, identity));
    auto inputs = Take(sandbox.ReadInputs());
    inputs.push_back(SwitchEvent(1000, SandboxInputAction::Accelerate, true));
    if (repeatBrake) inputs.push_back(SwitchEvent(2900, SandboxInputAction::Brake, false));
    if (steeringAtZero) inputs.push_back(AnalogEvent(0, SandboxInputAction::Steer, 400));
    NormalizeInputEvents(inputs, kTick);
    Take(sandbox.ReplaceInputs(std::move(inputs)));
    return sandbox;
}

void TestEquivalentDraw(const char *packs, const char *path) {
    auto settings = DefaultVelocityOptionSettings();
    settings["minTimeMs"] = "3000";
    settings["maxTimeMs"] = "3000";
    const auto evaluator = CreateVelocityEvaluator(settings, kTick);

    for (const bool shorterTie : {false, true}) {
        auto sandbox = FreshRace(packs, path, shorterTie);
        Check(Take(sandbox.ReadState()).playMode == PlayMode::Race, "this fixture needs a Race map");
        const EquivalentDraw mutator(shorterTie);
        SearchRunControl control;
        control.iterationLimit = 1u;
        control.sampleBestTimeline = false;
        SearchExecutionContext execution{sandbox, kTick, mutator, *evaluator, &control};
        execution.simulationHorizonMs = kHorizon;
        const auto result = BasicBruteForceSearch(false).Run(execution);
        Check(result.iterations == 1u, "equivalent draw must still count toward the limit");
        if (shorterTie) {
            Check(result.winningIterationIndex == 0u && result.evaluatorCalls == 2u,
                  "an equivalent but shorter draw can still win the existing tie-break");
        } else {
            Check(!result.winningIterationIndex && result.evaluatorCalls == 1u,
                  "an equivalent draw that cannot win should reuse the base's evaluation");
        }
    }
}

void TestSteeringTimestamp(const char *packs, const char *path) {
    auto settings = DefaultVelocityOptionSettings();
    settings["minTimeMs"] = "3000";
    settings["maxTimeMs"] = "3000";
    const auto evaluator = CreateVelocityEvaluator(settings, kTick);
    auto sandbox = FreshRace(packs, path, false, true);
    const EquivalentDraw mutator(false, true);
    SearchRunControl control;
    control.iterationLimit = 1u;
    SearchExecutionContext execution{sandbox, kTick, mutator, *evaluator, &control};
    execution.simulationHorizonMs = kHorizon;
    Check(BasicBruteForceSearch(false).Run(execution).evaluatorCalls == 2u,
          "first positive analog timestamp may activate a time-zero sub-dead-zone value");
}

void TestEmptyWindow(const char *packs, const char *path) {
    SearchRequest request(packs, path);
    request.backend = PhysicsBackend::OptimizedCpu;
    request.simulationHorizonMs = kHorizon;
    auto time = DefaultVelocityOptionSettings();
    time["minTimeMs"] = "3000";
    time["maxTimeMs"] = "3000";
    request.evaluationTarget = {kVelocityEvaluationId, time};
    auto deletion = DefaultInputDeletionSettings();
    deletion["minTimeMs"] = "2900";
    deletion["maxTimeMs"] = "2990";
    request.modifiers = {{kInputDeletionModifierId, deletion}};
    SearchRunControl control;
    control.iterationLimit = 4u;
    control.sampleBestTimeline = false;
    bool explained = false;
    try {
        static_cast<void>(RunSearch(request, &control));
    } catch (const std::invalid_argument &error) {
        explained = std::string_view(error.what()).find("No inputs to remove") != std::string_view::npos;
    }
    Check(explained, "empty deletion windows must explain why the search cannot start");
    control.iterationLimit = 0u;
    Check(RunSearch(request, &control).iterations == 0u, "base-only preview still works");
}

void TestFormatKnownSwitches() {
    const std::vector<SandboxInputEvent> original{
        SwitchEvent(100, SandboxInputAction::Accelerate, true),
        SwitchEvent(1000, SandboxInputAction::RaceRunning, true),
        SwitchEvent(1030, SandboxInputAction::Accelerate, false),
        SwitchEvent(1040, SandboxInputAction::Accelerate, false),
        SwitchEvent(1050, SandboxInputAction::Brake, false),
        SwitchEvent(1200, SandboxInputAction::Brake, true),
        SwitchEvent(1210, SandboxInputAction::Brake, true),
        SwitchEvent(1240, SandboxInputAction::Brake, false),
    };
    PhysicsSandboxStateView winner;
    winner.playMode = PlayMode::Race;
    const auto script = ParseInputScript(FormatResultInputScript(original, kVelocityEvaluationId, winner));
    Check(script && script.commands.size() == 3u && script.commands.front().userTimeMs == 20,
          "keep the release of a pre-start hold; remove only known repeated driving switches");
    auto withGas = original;
    withGas.insert(withGas.begin() + 5, AnalogEvent(1100, SandboxInputAction::Gas, 50000));
    Check(FormatResultInputScript(withGas, kVelocityEvaluationId, winner) == FormatInputScript(withGas),
          "digital timestamps must be preserved with competing analog gas");
    winner.playMode = PlayMode::Stunts;
    Check(FormatResultInputScript(original, kVelocityEvaluationId, winner) == FormatInputScript(original),
          "Stunts consumes control timestamps even when the value repeats");
}
void TestFormatKnownAnalogSteering(const char *packs, const char *path) {
    auto fixture = FreshRace(packs, path, false, true);
    auto original = Take(fixture.ReadInputs());
    original.push_back(AnalogEvent(1100, SandboxInputAction::Steer, 400)); // first positive timestamp
    original.push_back(AnalogEvent(1170, SandboxInputAction::Steer, 400)); // now safe
    original.push_back(AnalogEvent(1900, SandboxInputAction::Steer, -20000));
    original.push_back(AnalogEvent(2120, SandboxInputAction::Steer, -20000)); // now safe
    original.push_back(AnalogEvent(2500, SandboxInputAction::Steer, 0));
    NormalizeInputEvents(original, kTick);
    const auto winner = Take(fixture.ReadState());
    Check(winner.playMode == PlayMode::Race, "analog export proof needs a Race fixture");
    const auto old = ParseInputScript(FormatInputScript(original));
    const auto cleaned = ParseInputScript(FormatResultInputScript(original, kVelocityEvaluationId, winner));
    Check(old && cleaned && cleaned.commands.size() + 2 == old.commands.size(),
          "the Race result kept harmless repeated pure analog steering writes");
    auto mixed = original;
    mixed.push_back(SwitchEvent(1150, SandboxInputAction::SteerLeft, true));
    mixed.push_back(SwitchEvent(2200, SandboxInputAction::SteerLeft, false));
    NormalizeInputEvents(mixed, kTick);
    Check(FormatResultInputScript(mixed, kVelocityEvaluationId, winner) == FormatInputScript(mixed),
          "result cleanup touched timestamps that arbitrate with keyboard steering");

    auto reduced = original;
    DropRepeatedRaceControls(reduced, kTick);
    const auto stockExport = BuildInputScriptBaseline(original, old.commands, kTick);
    const auto newExport = BuildInputScriptBaseline(original, cleaned.commands, kTick);
    Check(DrivingInputTrace(original, kTick).Same(reduced),
          "cleanup removed a significant input from the winner");
    Check(stockExport && newExport && DrivingInputTrace(stockExport.events, kTick).Same(newExport.events),
          "cleanup changed the round-tripped text script's control trace");
    const auto vec = [](Vector3 v) { return std::array<float, 3>{v.x, v.y, v.z}; };
    for (const auto backend : {SimulationBackend::Reference, SimulationBackend::OptimizedCpu}) {
        PhysicsSandboxOptions options;
        options.backend = backend;
        options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
        options.tickDurationMs = kTick;
        options.simulationHorizonMs = kHorizon;
        const ReplayIdentity identity{path};
        const auto bytes = Take(ReadReplayFileUtf8(path, identity));
        const auto replay = [&](const std::vector<SandboxInputEvent> &inputs) {
            auto sb = Take(CreatePhysicsSandbox(Take(OpenInstalledPackDirectory(packs)), options));
            Take(sb.LoadScenario({bytes.data(), bytes.size()}, identity));
            Take(sb.ReplaceInputs(inputs));
            std::vector<PhysicsSandboxStateView> trace;
            for (auto tick = 0u; tick < kHorizon/kTick; ++tick) trace.push_back(Take(sb.AdvanceTicks(1u)));
            return trace;
        };
        auto compare = [&](const auto &before, const auto &after) {
            for (auto i = 0u; i < before.size(); ++i) {
                const auto &a = before[i], &b = after[i];
                Check(a.timeMs == b.timeMs && a.steering == b.steering && a.accelerate == b.accelerate &&
                      a.brake == b.brake && a.checkpointsCollected == b.checkpointsCollected &&
                      a.raceCompleted == b.raceCompleted && a.finishTimeMs == b.finishTimeMs &&
                      vec(a.car.position) == vec(b.car.position) && vec(a.car.linearSpeed) == vec(b.car.linearSpeed) &&
                      vec(a.car.angularSpeed) == vec(b.car.angularSpeed) &&
                      std::array{a.car.rotationX, a.car.rotationY, a.car.rotationZ, a.car.rotationW} ==
                      std::array{b.car.rotationX, b.car.rotationY, b.car.rotationZ, b.car.rotationW},
                      "original and cleaned script simulated different states");
            }
        };
        compare(replay(original), replay(reduced));
        compare(replay(stockExport.events), replay(newExport.events));
    }
}

// A segmented search puts steering back after a changed part as a steer and
// both keys (FV: RestoreSegmentControls), also in a run without keys.
void TestSegmentSteeringKeys() {
    PhysicsSandboxStateView winner;
    winner.playMode = PlayMode::Race;
    const auto script = [&](const std::vector<SandboxInputEvent> &events) {
        return FormatResultInputScript(events, kVelocityEvaluationId, winner);
    };
    const auto put = [](std::vector<SandboxInputEvent> &events, std::int32_t time, bool left, int steer) {
        events.push_back(SwitchEvent(time + 1, SandboxInputAction::SteerLeft, left));
        events.push_back(SwitchEvent(time + 1, SandboxInputAction::SteerRight, false));
        events.push_back(AnalogEvent(time + 2, SandboxInputAction::Steer, steer));
    };
    std::vector<SandboxInputEvent> analog{
        SwitchEvent(1000, SandboxInputAction::RaceRunning, true),
        AnalogEvent(1100, SandboxInputAction::Steer, 20000),
    };
    put(analog, 1200, false, -9000);
    const auto cleaned = script(analog);
    Check(cleaned.find("left") == std::string::npos && cleaned.find("right") == std::string::npos &&
          cleaned.find("steer -9000") != std::string::npos,
          "a result without keyboard steering shows left and right releases");

    std::vector<SandboxInputEvent> keys{
        SwitchEvent(1000, SandboxInputAction::RaceRunning, true),
        SwitchEvent(1100, SandboxInputAction::SteerLeft, true),
    };
    put(keys, 1200, false, 5000);
    const auto released = script(keys);
    Check(released.find("press left") != std::string::npos && released.find("rel left") != std::string::npos &&
          released.find("rel right") == std::string::npos,
          "the release of a held key was dropped, or one of a free key kept");

    std::vector<SandboxInputEvent> last{
        SwitchEvent(1000, SandboxInputAction::RaceRunning, true),
        AnalogEvent(1100, SandboxInputAction::Steer, 20000),
        SwitchEvent(1202, SandboxInputAction::SteerLeft, false),
    };
    auto kept = last;
    DropOverriddenSteeringKeys(kept, kTick);
    Check(kept.size() == last.size(), "a release that centres the steering was dropped");
}

// The engine decides: random keys and steers inside the ticks of a race steer
// and drive the same car at every tick without the dropped key events.
void TestDroppedSteeringKeysDriveTheSame(const char *packs, const char *path) {
    auto fixture = FreshRace(packs, path, false);
    const auto fixed = BuildInputScriptBaseline(Take(fixture.ReadInputs()), {}, kTick);
    Check(static_cast<bool>(fixed), "could not prepare a clean replay input timeline");
    const auto start = std::find_if(fixed.events.begin(), fixed.events.end(), [](const auto &event) {
        return event.action == SandboxInputAction::RaceRunning;
    });
    Check(start != fixed.events.end(), "fixture has no race start marker");
    auto original = fixed.events;
    original.push_back(SwitchEvent(start->timeMs + 10, SandboxInputAction::Accelerate, true));
    std::uint32_t state = 7u;
    const auto random = [&](std::uint32_t count) {
        state = state * 1664525u + 1013904223u;
        return (state >> 16u) % count;
    };
    for (std::int32_t time = start->timeMs + 1; time < static_cast<std::int32_t>(kHorizon); time += 1 + random(6u)) {
        if (random(3u) == 0u)
            original.push_back(AnalogEvent(time, SandboxInputAction::Steer, static_cast<int>(random(5u)) * 20000 - 40000));
        else
            original.push_back(SwitchEvent(time, random(2u) ? SandboxInputAction::SteerLeft
                                                            : SandboxInputAction::SteerRight, random(4u) == 0u));
    }
    std::stable_sort(original.begin(), original.end(),
                     [](const auto &a, const auto &b) { return a.timeMs < b.timeMs; });
    auto cleaned = original;
    DropOverriddenSteeringKeys(cleaned, kTick);
    std::printf("dropped %zu of %zu inputs\n", original.size() - cleaned.size(), original.size());
    Check(cleaned.size() + 20u < original.size(), "the random inputs have too few keys to drop");
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.tickDurationMs = kTick;
    options.simulationHorizonMs = kHorizon;
    const ReplayIdentity identity{path};
    const auto bytes = Take(ReadReplayFileUtf8(path, identity));
    const auto open = [&](const auto &inputs) {
        auto sandbox = Take(CreatePhysicsSandbox(Take(OpenInstalledPackDirectory(packs)), options));
        Take(sandbox.LoadScenario({bytes.data(), bytes.size()}, identity));
        Take(sandbox.ReplaceInputs(inputs));
        return sandbox;
    };
    auto before = open(original), after = open(cleaned);
    for (std::uint32_t t = 0; t < kHorizon / kTick; ++t) {
        const auto a = Take(before.AdvanceTicks(1u)), b = Take(after.AdvanceTicks(1u));
        Check(a.steering == b.steering && a.accelerate == b.accelerate && a.brake == b.brake &&
              a.car.position.x == b.car.position.x && a.car.position.y == b.car.position.y &&
              a.car.position.z == b.car.position.z, "a dropped steering key changed the race");
    }
}

void TestOffTickRoundTrip(const char *packs, const char *path, bool mixedPedal, bool replay) {
    auto fixture = FreshRace(packs, path, false);
    const auto recorded = Take(fixture.ReadInputs());
    const auto fixed = BuildInputScriptBaseline(recorded, {}, kTick);
    Check(static_cast<bool>(fixed), "could not prepare a clean replay input timeline");
    const auto start = std::find_if(fixed.events.begin(), fixed.events.end(), [](const auto &event) {
        return event.action == SandboxInputAction::RaceRunning;
    });
    Check(start != fixed.events.end(), "fixture has no race start marker");
    const auto origin = start->timeMs;
    auto winner = Take(fixture.ReadState());
    Check(winner.playMode == PlayMode::Race, "sub-tick export proof needs a Race fixture");

    const ReplayIdentity identity{path};
    const auto bytes = Take(ReadReplayFileUtf8(path, identity));
    const auto vec = [](Vector3 v) { return std::array<float, 3>{v.x, v.y, v.z}; };
    auto original = fixed.events;
    const auto sw = [&](int time, SandboxInputAction action, bool value) {
        original.push_back(SwitchEvent(origin + time, action, value));
    };
    const auto analog = [&](int time, SandboxInputAction action, int value) {
        original.push_back(AnalogEvent(origin + time, action, value));
    };
    sw(10, SandboxInputAction::Accelerate, true);
    if (!mixedPedal) sw(701, SandboxInputAction::SteerLeft, true);
    analog(702, SandboxInputAction::Steer, 20000);
    sw(901, SandboxInputAction::Accelerate, true);
    if (mixedPedal) analog(902, SandboxInputAction::Gas, 50000);
    else sw(902, SandboxInputAction::Brake, true);
    if (!mixedPedal) sw(1070, SandboxInputAction::SteerLeft, false);
    sw(1302, SandboxInputAction::Brake, false);
    if (mixedPedal) {
        // Neutral, and opposite priority at the next mixed tick.
        analog(1312, SandboxInputAction::Gas, 0);
        analog(1651, SandboxInputAction::Gas, -50000);
        sw(1652, SandboxInputAction::Accelerate, true);
    }
    sw(1900, SandboxInputAction::Respawn, true);
    sw(2200, SandboxInputAction::Accelerate, false);
    std::stable_sort(original.begin(), original.end(),
                     [](const auto &a, const auto &b) { return a.timeMs < b.timeMs; });
    // a search's winner, or a replay as it was recorded
    const auto exported = replay ? FormatReplayInputScript(original)
                                 : FormatResultInputScript(original, kVelocityEvaluationId, winner);
    const auto parsed = ParseInputScript(exported);
    Check(static_cast<bool>(parsed), "could not parse round-trip input text");
    const auto rebuilt = BuildInputScriptBaseline(original, parsed.commands, kTick);
    Check(static_cast<bool>(rebuilt), "could not rebuild the round-trip timeline");

    for (const auto backend : {SimulationBackend::Reference, SimulationBackend::OptimizedCpu}) {
        PhysicsSandboxOptions options;
        options.backend = backend;
        options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
        options.tickDurationMs = kTick;
        options.simulationHorizonMs = kHorizon;
        const auto open = [&](const auto &inputs) {
            auto sb = Take(CreatePhysicsSandbox(Take(OpenInstalledPackDirectory(packs)), options));
            Take(sb.LoadScenario({bytes.data(), bytes.size()}, identity));
            Take(sb.ReplaceInputs(inputs));
            return sb;
        };
        auto raw = open(original), rebuiltSandbox = open(rebuilt.events);
        for (std::uint32_t t = 0; t < kHorizon / kTick; ++t) {
            const auto a = Take(raw.AdvanceTicks(1u)), b = Take(rebuiltSandbox.AdvanceTicks(1u));
            if (a.accelerate != b.accelerate || a.brake != b.brake || a.steering != b.steering) {
                std::fprintf(stderr, "controls differ at %llu: %.3f/%.3f/%.3f vs %.3f/%.3f/%.3f\n",
                             static_cast<unsigned long long>(a.timeMs), a.accelerate, a.brake, a.steering,
                             b.accelerate, b.brake, b.steering);
                throw std::runtime_error("export collapsed a meaningful sub-tick priority");
            }
            Check(a.timeMs == b.timeMs && a.respawnCount == b.respawnCount &&
                  a.finishTimeMs == b.finishTimeMs && a.checkpointsCollected == b.checkpointsCollected &&
                  vec(a.car.position) == vec(b.car.position) && vec(a.car.linearSpeed) == vec(b.car.linearSpeed) &&
                  vec(a.car.angularSpeed) == vec(b.car.angularSpeed) &&
                  std::array{a.car.rotationX, a.car.rotationY, a.car.rotationZ, a.car.rotationW} ==
                  std::array{b.car.rotationX, b.car.rotationY, b.car.rotationZ, b.car.rotationW},
                  "segment result text round trip changed the simulated car");
        }
    }
    Check(exported.find("gas ") == std::string::npos, "ambiguous or gas-free Race export retained Gas");
}

// Off-tick inputs of one device are written as they were recorded: only
// controls that rounding would change are rewritten.
void TestPlainReplayScript() {
    const std::vector<SandboxInputEvent> recorded{
            SwitchEvent(0, SandboxInputAction::RaceRunning, true),
            SwitchEvent(3, SandboxInputAction::Accelerate, true),
            SwitchEvent(701, SandboxInputAction::SteerLeft, true),
            SwitchEvent(706, SandboxInputAction::SteerRight, true),
            SwitchEvent(1203, SandboxInputAction::SteerLeft, false),
            AnalogEvent(1511, SandboxInputAction::Steer, 20000),
            AnalogEvent(1517, SandboxInputAction::Steer, -4000)};
    Check(FormatReplayInputScript(recorded) == FormatInputScript(recorded), "extraction rewrote plain inputs");
}

}  // namespace

int main(int argc, char **argv) {
    if (argc != 3 && argc != 4) return 2;
    const auto part = argc == 4 ? forevertas::tests::ParsePart(argv[3]) : forevertas::tests::TestPart{};
    if (!part) return 2;
    int failed = 0;
    std::size_t index = 0u;
    const auto run = [&](const char *name, const auto &test) {
        if (!part->Has(index++)) return;
        const auto start = std::chrono::steady_clock::now();
        try {
            test();
            std::printf("PASS: %s (%.1f s)\n", name,
                        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
        } catch (const std::exception &error) {
            ++failed;
            std::fprintf(stderr, "FAIL: %s: %s\n", name, error.what());
        }
    };
    run("known equal score and shorter-script tie break", [&] { TestEquivalentDraw(argv[1], argv[2]); });
    run("time-zero steering arbitration", [&] { TestSteeringTimestamp(argv[1], argv[2]); });
    run("empty deletion validation", [&] { TestEmptyWindow(argv[1], argv[2]); });
    run("only redundant race result switches removed", TestFormatKnownSwitches);
    run("safe Race steering cleanup with reference and optimized parity", [&] { TestFormatKnownAnalogSteering(argv[1], argv[2]); });
    run("off-tick steering round trip", [&] { TestOffTickRoundTrip(argv[1], argv[2], false, false); });
    run("off-tick mixed pedal round trip", [&] { TestOffTickRoundTrip(argv[1], argv[2], true, false); });
    run("recorded off-tick steering round trip", [&] { TestOffTickRoundTrip(argv[1], argv[2], false, true); });
    run("recorded off-tick mixed pedal round trip", [&] { TestOffTickRoundTrip(argv[1], argv[2], true, true); });
    run("replays without mixed inputs extract as recorded", TestPlainReplayScript);
    run("steering keys a segmented search puts back", TestSegmentSteeringKeys);
    run("dropped steering keys drive the same race", [&] { TestDroppedSteeringKeysDriveTheSame(argv[1], argv[2]); });
    return failed == 0 ? 0 : 1;
}
