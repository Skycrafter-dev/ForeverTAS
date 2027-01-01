#ifndef FOREVERTAS_SHARE_SHARE_RUN_H
#define FOREVERTAS_SHARE_SHARE_RUN_H

// Run codes against the simulation: making one from a scenario and an input
// script, and applying one: the map rebuilt as a Challenge.Gbx, the inputs
// replayed on it, the result checked against the one the code carries.
//
// Every function here loads the Packs and simulates: call them off the UI
// thread. They write nothing but the rebuilt map.

#include "share/share_code.h"

#include <forevervalidator/experimental/physics_sandbox.h>
#include <forevervalidator/validation.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace forevertas::share {

// The validation seed a sandbox on `scenario` needs set: none for a replay
// (it carries its own), the run's for a map.
struct RunScenario {
    std::string packDirectory;
    std::string path;  // a Replay.Gbx or a Challenge.Gbx
    std::optional<std::uint32_t> validationSeed;
};

// RunResult::stateHash of a state: FNV-1a over the car, the race progress
// and the finish, folded to 32 bits.
std::uint32_t RunStateHash(const forevervalidator::experimental::PhysicsSandboxStateView &state);

struct RunSimulation {
    RunResult result;
    std::string error;  // empty on success
};

// Simulates the inputs as a search does (canonical timeline, exact physics
// on the optimized CPU) until the race finishes or `untilMs` is reached.
RunSimulation SimulateRun(const RunScenario &scenario, const std::vector<ShareInput> &inputs,
                          std::uint32_t untilMs);

struct MadeRunCode {
    std::string text;
    RunCode run;
    std::string error;  // empty on success; a sentence for the UI
    bool canceled = false;
};

// The run code of an input script on a scenario: the scenario's map, the
// seed (the replay's, or `scenario.validationSeed` for a map), the script's
// commands and the result they reach within `simulationHorizonMs`
// (kMaximumRunCodeTimeMs at most). `cancelled` ends it (canceled, with an error).
MadeRunCode MakeRunCode(const RunScenario &scenario, std::string_view inputScript,
                        std::uint32_t simulationHorizonMs,
                        const std::atomic<bool> *cancelled = nullptr);

struct RebuiltMap {
    std::string path;
    bool reused = false;  // the same map was already there
    std::string error;
};

// Writes the run's map as <directory>/<map UID>.Challenge.Gbx, or reuses the
// file when it holds the same map. A different map with the same UID goes
// to <UID>-<check value>.Challenge.Gbx.
RebuiltMap RebuildRunMap(const RunCode &run, const std::string &directory);

enum class RunApplyStatus : std::uint8_t {
    Ready,
    MapFailed,         // the map could not be written or loaded
    SimulationFailed,  // the inputs could not be replayed
    Differs,           // the replay does not reach the code's result
};

struct AppliedRun {
    RunApplyStatus status = RunApplyStatus::MapFailed;
    std::string message;          // a sentence for the UI when not Ready
    std::string scenarioPath;     // the rebuilt map
    std::uint32_t validationSeed = 0u;
    std::string inputScript;      // the inputs as script text
    RunResult reached;            // what the replay reached
};

// Checking a run code before anything is written: the map built in memory,
// the inputs replayed on it (cancelable, the race time reached so far for a
// progress bar), the result compared with the code's.
struct RunCheckControl {
    const std::atomic<bool> *cancelled = nullptr;
    std::atomic<std::uint32_t> *reachedMs = nullptr;
    // The map is loaded: read anything else from it (its scene...).
    std::function<void(forevervalidator::experimental::PhysicsSandbox &)> loaded;
};

struct RunCheck {
    RunApplyStatus status = RunApplyStatus::MapFailed;
    std::string message;  // a sentence for the UI when not Ready
    bool canceled = false;
    RunResult reached;
};

RunCheck CheckRun(const RunCode &run, const std::string &packDirectory, const RunCheckControl &control);

// Rebuilds the map into `mapsDirectory`, replays the inputs and checks the
// result. Ready: open scenarioPath with validationSeed and inputScript.
AppliedRun ApplyRunCode(const RunCode &run, const std::string &packDirectory,
                        const std::string &mapsDirectory);

// A run code that only shares its map (a TAS together session's): refused when it holds a run, which would be
// simulated here for as long as it says. Checked as CheckRun does (`cancelled` ends it), then the map is written.
constexpr std::uint32_t kMapCodeLongestMs = 5000u;
AppliedRun ApplyMapCode(const RunCode &run, const std::string &packDirectory, const std::string &mapsDirectory,
                        const std::atomic<bool> *cancelled = nullptr);

}  // namespace forevertas::share

#endif
