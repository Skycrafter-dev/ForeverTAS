// Run codes on real replays: the code of a replay's own inputs, the map
// rebuilt from it, the same simulation tick by tick on both maps, the
// replay's finish time, the map file reused by a second paste, a run whose
// inputs were changed refused, and the seed's effect.
//
//   forevertas-share-run-tests <Packs> <replay>...

#include "mutations/replay_input_script.h"
#include "replay_file_io.h"
#include "searches/search_runner.h"
#include "share/share_run.h"

#include <forevervalidator/experimental/challenge_content.h>
#include <forevervalidator/experimental/physics_sandbox.h>
#include <forevervalidator/native.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace forevertas;
using namespace forevertas::share;
namespace fv = forevervalidator;
namespace fvx = forevervalidator::experimental;

int failures = 0;

void Check(bool condition, const std::string &what) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    }
}

template <typename T, typename E>
T Require(fv::DiscriminatedResult<T, E> result, const char *operation) {
    if (!result) throw std::runtime_error(std::string(operation) + ": " + result.Error().diagnostic);
    return std::move(result).Value();
}

struct Sandbox {
    fvx::PhysicsSandbox sandbox;
    fvx::PhysicsSandboxStateView state;
};

Sandbox Start(const std::string &packs, const std::string &path, std::optional<std::uint32_t> seed,
              const std::vector<ShareInput> &inputs, std::uint32_t horizonMs) {
    fvx::PhysicsSandboxOptions options;
    options.backend = fv::SimulationBackend::OptimizedCpu;
    options.tickDurationMs = kSearchTickDurationMs;
    options.timelineMode = fvx::PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = horizonMs;
    options.validationSeed = seed;
    fvx::PhysicsSandbox sandbox = Require(
            fvx::CreatePhysicsSandbox(Require(fv::OpenInstalledPackDirectory(packs), "packs"), options),
            "sandbox");
    const fv::AssetBytes bytes = Require(ReadReplayFileUtf8(path), "read");
    Require(sandbox.LoadScenario({bytes.data(), bytes.size()}, fv::ReplayIdentity{path}), "load");
    const InputScriptParseResult parsed = ParseInputScript(ShareInputsToScript(inputs));
    const InputScriptBaselineResult baseline = BuildInputScriptBaseline(
            Require(sandbox.ReadInputs(), "inputs"), parsed.commands, kSearchTickDurationMs);
    if (!baseline) throw std::runtime_error(*baseline.error);
    Require(sandbox.ReplaceInputs(baseline.events), "replace");
    fvx::PhysicsSandboxStateView state = Require(sandbox.ReadState(), "state");
    return {std::move(sandbox), std::move(state)};
}

void TestReplay(const std::string &packs, const std::string &replay, const std::string &maps) {
    const auto started = std::chrono::steady_clock::now();
    const std::string name = std::filesystem::u8path(replay).filename().u8string();
    const fv::AssetBytes bytes = Require(ReadReplayFileUtf8(replay), "read replay");
    const auto content = fvx::ReadScenarioContent({bytes.data(), bytes.size()});
    Check(static_cast<bool>(content), name + ": map content");
    if (!content) return;
    const std::optional<std::uint32_t> raceTime = content.Value().raceTimeMs;
    const std::uint32_t horizon = (raceTime.value_or(60000u) / 10u + 100u) * 10u;

    const std::string script = ExtractReplayInputScript(packs, replay);
    const MadeRunCode made = MakeRunCode({packs, replay, std::nullopt}, script, horizon);
    Check(made.error.empty(), name + ": run code: " + made.error);
    if (!made.error.empty()) return;
    Check(made.run.validationSeed == content.Value().validationSeed, name + ": the replay's seed");
    Check(made.run.result.finished, name + ": the replay's inputs finish");
    const std::atomic<bool> cancelled{true};
    const MadeRunCode stopped = MakeRunCode({packs, replay, std::nullopt}, script, horizon, &cancelled);
    Check(stopped.canceled && !made.canceled && stopped.text.empty() && !stopped.error.empty(),
          name + ": a run code being made can be cancelled");
    if (raceTime) {
        Check(made.run.result.timeMs / 10u * 10u == *raceTime,
              name + ": finish " + std::to_string(made.run.result.timeMs) + " ms, replay " +
                      std::to_string(*raceTime) + " ms");
    }

    // The longest search end there is: the run is still made, and the
    // sandbox gets no more than the longest run's ticks.
    const MadeRunCode capped = MakeRunCode({packs, replay, std::nullopt}, script, kMaximumSimulationHorizonMs);
    Check(capped.error.empty() && capped.text == made.text, name + ": with the longest search end: " + capped.error);
    for (const std::uint32_t timeMs : {kMaximumRunCodeTimeMs + 20u, 2147000000u, 0xffffffffu}) {
        RunCode endless = made.run;
        endless.result = {false, timeMs, 0u, 0u};
        const RunCheck check = CheckRun(endless, packs, {});
        Check(check.status == RunApplyStatus::SimulationFailed && check.message.find("3 hours") != std::string::npos,
              name + ": a run of " + std::to_string(timeMs) + " ms is not simulated: " + check.message);
    }

    const ParsedShareText parsed = ParseShareText(made.text);
    Check(!parsed.problem && parsed.code.run && *parsed.code.run == made.run,
          name + ": exact decode " + ShareCodeErrorMessage(parsed.problem));
    if (!parsed.code.run) return;
    const RunCode &run = *parsed.code.run;

    const AppliedRun applied = ApplyRunCode(run, packs, maps);
    Check(applied.status == RunApplyStatus::Ready, name + ": applies: " + applied.message);
    if (applied.status != RunApplyStatus::Ready) return;
    Check(ShareInputsFromScript(applied.inputScript) == std::optional<std::vector<ShareInput>>(made.run.inputs),
          name + ": the script carries the inputs");
    const RebuiltMap again = RebuildRunMap(run, maps);
    Check(again.reused && again.path == applied.scenarioPath, name + ": a second paste reuses the map");
    // Two different maps may have the same UID. The second gets its own
    // file, while each paste must still recover the right original.
    RunCode variant = run;
    variant.map.isLapRace = true;
    variant.map.lapCount = run.map.lapCount == 2u ? 3u : 2u;
    const RebuiltMap alternate = RebuildRunMap(variant, maps);
    const RebuiltMap alternateAgain = RebuildRunMap(variant, maps);
    const RebuiltMap originalAgain = RebuildRunMap(run, maps);
    Check(alternate.error.empty() && alternate.path != applied.scenarioPath &&
                  alternateAgain.reused && alternateAgain.path == alternate.path &&
                  originalAgain.reused && originalAgain.path == applied.scenarioPath,
          name + ": a map with the same UID never overwrites the original");
    // A UID that is a Windows device name, or ends in dots or spaces, still
    // names a file of its own.
    for (const auto &[uid, file] : std::vector<std::pair<std::string, std::string>>{
                 {"CON", "CON_"}, {"nul", "nul_"}, {"COM1", "COM1_"}, {"Lpt9", "Lpt9_"}, {"AUX", "AUX_"},
                 {"PRN", "PRN_"}, {"CONSOLE", "CONSOLE"}, {"map. .", "map___"}, {"", "map"}}) {
        RunCode named = run;
        named.map.map.id = uid;
        const RebuiltMap written = RebuildRunMap(named, maps);
        const std::string stem = std::filesystem::u8path(written.path).filename().u8string();
        Check(written.error.empty() && stem.rfind(file + ".Challenge.Gbx", 0u) == 0u,
              name + ": the map of UID \"" + uid + "\" is " + stem);
    }

    // Tick by tick on the replay and on the rebuilt map with the code's seed.
    Sandbox original = Start(packs, replay, std::nullopt, made.run.inputs, horizon);
    Sandbox rebuilt = Start(packs, applied.scenarioPath, applied.validationSeed, run.inputs, horizon);
    long long firstDifference = RunStateHash(original.state) == RunStateHash(rebuilt.state) ? -1 : 0;
    while (firstDifference < 0 && original.state.timeMs < horizon && !original.state.raceCompleted) {
        original.state = Require(original.sandbox.AdvanceTicks(1u), "advance");
        rebuilt.state = Require(rebuilt.sandbox.AdvanceTicks(1u), "advance");
        if (RunStateHash(original.state) != RunStateHash(rebuilt.state)) {
            firstDifference = static_cast<long long>(original.state.tick);
        }
    }
    Check(firstDifference < 0, name + ": tick-identical, first difference at tick " +
                                       std::to_string(firstDifference));
    Check(rebuilt.state.raceCompleted == original.state.raceCompleted &&
                  rebuilt.state.finishTimeMs == original.state.finishTimeMs,
          name + ": the same finish");

    // A run whose second half of inputs is gone is refused.
    RunCode changed = run;
    changed.inputs.resize(changed.inputs.size() / 2u);
    const AppliedRun refused = ApplyRunCode(changed, packs, maps);
    Check(refused.status == RunApplyStatus::Differs, name + ": a changed run is refused");
    // A code that is to share only its map (a TAS together session's): no run
    // is simulated for it, whatever length it says, and leaving ends it.
    Check(ApplyMapCode(run, packs, maps).status != RunApplyStatus::Ready, name + ": a run is not a map code");
    RunCode endless = run;
    endless.inputs.clear();
    endless.result.finished = false;
    endless.result.timeMs = 2000000000u;
    Check(ApplyMapCode(endless, packs, maps).status != RunApplyStatus::Ready, name + ": an endless map code is refused");
    const MadeRunCode mapOnly = MakeRunCode({packs, applied.scenarioPath, run.validationSeed}, std::string_view(), 1000u);
    const std::string elsewhere = maps + "/session";
    const std::atomic<bool> left{true};
    Check(mapOnly.error.empty() && ApplyMapCode(mapOnly.run, packs, elsewhere, &left).status != RunApplyStatus::Ready &&
                  !std::filesystem::exists(std::filesystem::u8path(elsewhere)),
          name + ": a map nobody waits for any more is not written");
    const AppliedRun shared = ApplyMapCode(mapOnly.run, packs, elsewhere);
    Check(shared.status == RunApplyStatus::Ready && std::filesystem::exists(std::filesystem::u8path(shared.scenarioPath)) &&
                  shared.validationSeed == run.validationSeed,
          name + ": a map code gives its map: " + shared.message);
    // The seed is part of the run: the rebuilt map without it is another race.
    if (run.validationSeed != 0u) {
        const RunSimulation unseeded =
                SimulateRun({packs, applied.scenarioPath, 0u}, run.inputs, run.result.timeMs + 10u);
        Check(unseeded.error.empty() && unseeded.result != run.result, name + ": the seed matters");
    }
    std::printf("%s\t%zu blocks\t%zu inputs\t%zu characters\tfinish %u ms\t%.1f s\n", name.c_str(),
                run.map.blocks.size(), run.inputs.size(), ShareTextCharacterCount(made.text),
                run.result.timeMs,
                std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
    std::fflush(stdout);
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: forevertas-share-run-tests <Packs> <replay>...\n");
        return 2;
    }
    const std::filesystem::path maps =
            std::filesystem::temp_directory_path() / ("forevertas-share-maps-" +
             std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        // The reserved-name cases deliberately use the same test UIDs
        // for every replay. A prior replay must not preoccupy those names.
        for (int index = 2; index < argc; ++index)
            TestReplay(argv[1], argv[index], (maps / std::to_string(index)).u8string());
    } catch (const std::exception &error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        ++failures;
    }
    std::error_code ignored;
    std::filesystem::remove_all(maps, ignored);
    if (failures != 0) {
        std::fprintf(stderr, "%d share run checks failed\n", failures);
        return 1;
    }
    std::printf("share run tests passed\n");
    return 0;
}
