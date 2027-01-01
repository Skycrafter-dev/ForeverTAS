#include "share/share_run.h"

#include "mutations/input_event_formatter.h"
#include "replay_file_io.h"
#include "searches/search_runner.h"

#include <forevervalidator/experimental/challenge_content.h>
#include <forevervalidator/experimental/physics_sandbox.h>
#include <forevervalidator/native.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>

namespace forevertas::share {
namespace {

namespace fv = forevervalidator;
namespace fvx = forevervalidator::experimental;

template <typename T, typename E>
T Require(fv::DiscriminatedResult<T, E> result, const char *operation) {
    if (!result) {
        std::string message = operation;
        if (!result.Error().diagnostic.empty()) message += ": " + result.Error().diagnostic;
        throw std::runtime_error(message);
    }
    return std::move(result).Value();
}

struct Hash {
    std::uint64_t value = 1469598103934665603ull;

    template <typename T>
    void Add(const T &field) {
        unsigned char bytes[sizeof(T)];
        std::memcpy(bytes, &field, sizeof(T));
        for (const unsigned char byte : bytes) {
            value = (value ^ byte) * 1099511628211ull;
        }
    }

    void Add(const fv::Vector3 &vector) {
        Add(vector.x);
        Add(vector.y);
        Add(vector.z);
    }
};

}  // namespace

std::uint32_t RunStateHash(const fvx::PhysicsSandboxStateView &state) {
    Hash hash;
    const fvx::PhysicsSandboxCarState &car = state.car;
    hash.Add(state.tick);
    hash.Add(state.timeMs);
    for (const float value : {car.rotationX, car.rotationY, car.rotationZ, car.rotationW,
                              car.signedSpeed, car.turbo, car.cameraFlightTransition, car.rpm,
                              car.turningRate, car.turboBoostFactor, state.accelerate, state.brake,
                              state.steering}) {
        hash.Add(value);
    }
    for (const fv::Vector3 &vector : {car.position, car.linearSpeed, car.angularSpeed, car.force,
                                      car.torque, car.cameraSupportUp, car.localSpeed}) {
        hash.Add(vector);
    }
    hash.Add(car.burning);
    hash.Add(car.gearChanged);
    hash.Add(car.wheelContact);
    hash.Add(car.wheelHasSurface);
    hash.Add(car.freeWheeling);
    hash.Add(car.lateralContact);
    hash.Add(car.sliding);
    hash.Add(car.gear);
    hash.Add(car.turboType);
    hash.Add(car.wheelSliding);
    hash.Add(car.wheelSurface);
    hash.Add(state.checkpointsCollected);
    hash.Add(state.checkpointsTotal);
    hash.Add(state.currentLapCheckpoints);
    hash.Add(state.passedCheckpointSlots);
    hash.Add(state.completedLaps);
    hash.Add(state.totalLaps);
    hash.Add(state.raceCompleted);
    if (state.raceGivenUp) hash.Add(state.raceGivenUp);
    hash.Add(state.finishTimeMs.value_or(0xffffffffu));
    hash.Add(state.respawnCount);
    hash.Add(state.stuntsScore.value_or(0xffffffffu));
    if (state.finishTime.has_value()) {
        hash.Add(state.finishTime->lowerBoundNs);
        hash.Add(state.finishTime->upperBoundNs);
        hash.Add(state.finishTime->estimatedNs);
    }
    for (const fvx::PhysicsSandboxAcceptedCheckpointEvent &event : state.acceptedCheckpointEvents) {
        hash.Add(event.checkpointSlot);
        hash.Add(event.checkpointIndex);
        hash.Add(event.lap);
        hash.Add(event.tick);
        hash.Add(event.timeMs);
        hash.Add(event.finish);
    }
    return static_cast<std::uint32_t>(hash.value ^ (hash.value >> 32));
}

namespace {

std::vector<ParsedInputCommand> ToCommands(const std::vector<ShareInput> &inputs) {
    const InputScriptParseResult parsed = ParseInputScript(ShareInputsToScript(inputs));
    if (!parsed) throw std::runtime_error("the inputs do not form a script: " + *parsed.error);
    return parsed.commands;
}

// The error of a simulation its caller cancelled.
constexpr const char *kCanceled = "canceled";

RunSimulation Simulate(const RunScenario &scenario, const fv::AssetBytes &bytes,
                       const std::vector<ShareInput> &inputs, std::uint32_t untilMs,
                       const RunCheckControl *control = nullptr) {
    RunSimulation simulation;
    const auto cancelled = [control] {
        return control != nullptr && control->cancelled != nullptr && control->cancelled->load();
    };
    if (cancelled()) return {{}, kCanceled};   // (before the map is loaded, which can't be cut short)
    try {
        const std::uint32_t tick = kSearchTickDurationMs;
        // (checked here too: the sandbox makes room for every tick at once)
        if (untilMs > kMaximumRunCodeTimeMs + tick) throw std::runtime_error("the run is over 3 hours long");
        fvx::PhysicsSandboxOptions options;
        options.backend = fv::SimulationBackend::OptimizedCpu;
        options.tickDurationMs = tick;
        options.timelineMode = fvx::PhysicsSandboxTimelineMode::Canonical;
        options.simulationHorizonMs = std::max(tick, (untilMs + tick - 1u) / tick * tick);
        options.validationSeed = scenario.validationSeed;
        fvx::PhysicsSandbox sandbox = Require(
                fvx::CreatePhysicsSandbox(
                        Require(fv::OpenInstalledPackDirectory(scenario.packDirectory),
                                "opening the Packs directory"),
                        options),
                "creating the sandbox");
        const fv::ReplayIdentity identity{scenario.path};
        Require(sandbox.LoadScenario({bytes.data(), bytes.size()}, identity), "loading the map");
        if (control != nullptr && control->loaded) control->loaded(sandbox);
        const InputScriptBaselineResult baseline = BuildInputScriptBaseline(
                Require(sandbox.ReadInputs(), "reading the inputs"), ToCommands(inputs), tick);
        if (!baseline) throw std::runtime_error(*baseline.error);
        Require(sandbox.ReplaceInputs(baseline.events), "replacing the inputs");
        fvx::PhysicsSandboxStateView state = Require(sandbox.ReadState(), "reading the state");
        while (!state.raceCompleted && !state.raceGivenUp && state.timeMs < untilMs) {
            if (cancelled()) {
                simulation.error = kCanceled;
                return simulation;
            }
            state = Require(sandbox.AdvanceTicks(1u), "simulating");
            if (control != nullptr && control->reachedMs != nullptr) control->reachedMs->store(state.timeMs);
        }
        simulation.result.finished = state.raceCompleted && state.finishTimeMs.has_value();
        simulation.result.timeMs = simulation.result.finished ? *state.finishTimeMs : untilMs;
        simulation.result.checkpoints = state.checkpointsCollected;
        simulation.result.stateHash = RunStateHash(state);
    } catch (const std::exception &error) {
        simulation.error = error.what();
    }
    return simulation;
}

fv::AssetBytes ReadScenario(const std::string &path) {
    return Require(ReadReplayFileUtf8(path, fv::ReplayIdentity{path}), "reading the map");
}

std::string SafeFileStem(const std::string &uid) {
    std::string stem;
    for (const char character : uid) {
        const bool safe = (character >= 'A' && character <= 'Z') ||
                          (character >= 'a' && character <= 'z') ||
                          (character >= '0' && character <= '9') || character == '_' ||
                          character == '-';
        stem.push_back(safe ? character : '_');
    }
    if (stem.empty()) stem = "map";
    stem = stem.substr(0u, 64u);
    // Windows' device names (CON, NUL, COM1...) name no file, whatever follows
    std::string upper;
    for (const char character : stem) {
        upper.push_back(character >= 'a' && character <= 'z' ? static_cast<char>(character - 'a' + 'A') : character);
    }
    const bool device = upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL" ||
            (upper.size() == 4u && (upper.rfind("COM", 0u) == 0u || upper.rfind("LPT", 0u) == 0u) &&
             upper[3] >= '0' && upper[3] <= '9');
    if (device) stem += '_';
    return stem;
}

std::uint32_t Crc32(const fv::AssetBytes &bytes) {
    std::uint32_t crc = 0xffffffffu;
    for (const std::byte byte : bytes) {
        crc ^= static_cast<std::uint8_t>(byte);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

std::optional<fv::AssetBytes> ReadFile(const std::filesystem::path &path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return std::nullopt;
    const std::string bytes{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    fv::AssetBytes result(bytes.size());
    std::memcpy(result.data(), bytes.data(), bytes.size());
    return result;
}

bool WriteFileAtomically(const std::filesystem::path &path, const fv::AssetBytes &bytes) {
    std::filesystem::path temporary = path;
    temporary += ".part";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        if (!stream) return false;
        stream.write(reinterpret_cast<const char *>(bytes.data()),
                     static_cast<std::streamsize>(bytes.size()));
        if (!stream) return false;
    }
    std::error_code error;
    std::filesystem::rename(temporary, path, error);
    if (error) {
        std::filesystem::remove(temporary, error);
        return false;
    }
    return true;
}

}  // namespace

RunSimulation SimulateRun(const RunScenario &scenario, const std::vector<ShareInput> &inputs,
                          std::uint32_t untilMs) {
    try {
        return Simulate(scenario, ReadScenario(scenario.path), inputs, untilMs);
    } catch (const std::exception &error) {
        return {{}, error.what()};
    }
}

MadeRunCode MakeRunCode(const RunScenario &scenario, std::string_view inputScript,
                        std::uint32_t simulationHorizonMs, const std::atomic<bool> *cancelled) {
    MadeRunCode made;
    try {
        const fv::AssetBytes bytes = ReadScenario(scenario.path);
        auto content = fvx::ReadScenarioContent({bytes.data(), bytes.size()});
        if (!content) {
            made.error = "This map can't be put in a run code: " + content.Error().diagnostic + ".";
            return made;
        }
        std::string scriptError;
        std::optional<std::vector<ShareInput>> inputs = ShareInputsFromScript(inputScript, &scriptError);
        if (!inputs) {
            made.error = "The inputs can't be read: " + scriptError;
            return made;
        }
        RunScenario simulated = scenario;
        if (content.Value().replay) simulated.validationSeed.reset();
        const RunCheckControl control{cancelled, nullptr, {}};
        const RunSimulation simulation = Simulate(
                simulated, bytes, *inputs, std::min(simulationHorizonMs, kMaximumRunCodeTimeMs), &control);
        made.canceled = simulation.error == kCanceled;
        if (!simulation.error.empty()) {
            made.error = "The run can't be simulated: " + simulation.error + ".";
            return made;
        }
        made.run.map = std::move(content.Value().challenge);
        made.run.validationSeed = content.Value().replay ? content.Value().validationSeed
                                                         : scenario.validationSeed.value_or(0u);
        made.run.inputs = std::move(*inputs);
        made.run.result = simulation.result;
        const ShareEncodeResult encoded = EncodeRunCode(made.run);
        if (encoded.problem) {
            made.error = ShareCodeErrorMessage(encoded.problem);
            return made;
        }
        made.text = encoded.text;
    } catch (const std::exception &error) {
        made.error = std::string("The run code can't be made: ") + error.what() + ".";
    }
    return made;
}

RebuiltMap RebuildRunMap(const RunCode &run, const std::string &directory) {
    RebuiltMap rebuilt;
    const fv::AssetBytes bytes = fvx::WriteChallengeGbx(run.map);
    if (bytes.empty()) {
        rebuilt.error = "The map could not be rebuilt.";
        return rebuilt;
    }
    std::error_code error;
    const std::filesystem::path folder = std::filesystem::u8path(directory);
    std::filesystem::create_directories(folder, error);
    if (error) {
        rebuilt.error = "The maps folder can't be created: " + error.message() + ".";
        return rebuilt;
    }
    const std::string stem = SafeFileStem(run.map.map.id);
    char suffix[16];
    std::snprintf(suffix, sizeof suffix, "-%08x", static_cast<unsigned>(Crc32(bytes)));
    for (const std::string &name : {stem, stem + suffix}) {
        const std::filesystem::path path = folder / std::filesystem::u8path(name + ".Challenge.Gbx");
        if (std::filesystem::exists(path, error)) {
            const std::optional<fv::AssetBytes> existing = ReadFile(path);
            if (existing && *existing == bytes) {
                rebuilt.path = path.u8string();
                rebuilt.reused = true;
                return rebuilt;
            }
            continue;
        }
        if (!WriteFileAtomically(path, bytes)) {
            rebuilt.error = "The map can't be written to " + path.u8string() + ".";
            return rebuilt;
        }
        rebuilt.path = path.u8string();
        return rebuilt;
    }
    rebuilt.error = "Another map with the same UID is in the maps folder.";
    return rebuilt;
}

RunCheck CheckRun(const RunCode &run, const std::string &packDirectory, const RunCheckControl &control) {
    RunCheck check;
    const fv::AssetBytes bytes = fvx::WriteChallengeGbx(run.map);
    if (bytes.empty()) {
        check.status = RunApplyStatus::MapFailed;
        check.message = "The map can't be built from this code.";
        return check;
    }
    const std::string name = SafeFileStem(run.map.map.id) + ".Challenge.Gbx";
    const RunSimulation simulation =
            Simulate({packDirectory, name, run.validationSeed}, bytes, run.inputs,
                     run.result.finished ? run.result.timeMs + kSearchTickDurationMs : run.result.timeMs,
                     &control);
    if (simulation.error == kCanceled) {
        check.canceled = true;
        check.status = RunApplyStatus::SimulationFailed;
        check.message = "Canceled.";
        return check;
    }
    if (!simulation.error.empty()) {
        check.status = simulation.error.rfind("loading the map", 0u) == 0u ? RunApplyStatus::MapFailed
                                                                         : RunApplyStatus::SimulationFailed;
        check.message = (check.status == RunApplyStatus::MapFailed ? "The map can't be built from this code: "
                                                                   : "The inputs can't be replayed: ") +
                simulation.error + ".";
        return check;
    }
    check.reached = simulation.result;
    if (simulation.result != run.result) {
        check.status = RunApplyStatus::Differs;
        check.message = "Replaying this run here doesn't reach the result it was shared with.";
        return check;
    }
    check.status = RunApplyStatus::Ready;
    return check;
}

AppliedRun ApplyRunCode(const RunCode &run, const std::string &packDirectory,
                        const std::string &mapsDirectory) {
    AppliedRun applied;
    applied.validationSeed = run.validationSeed;
    applied.inputScript = ShareInputsToScript(run.inputs);
    const RebuiltMap rebuilt = RebuildRunMap(run, mapsDirectory);
    if (!rebuilt.error.empty()) {
        applied.status = RunApplyStatus::MapFailed;
        applied.message = rebuilt.error;
        return applied;
    }
    applied.scenarioPath = rebuilt.path;
    const RunSimulation simulation =
            SimulateRun({packDirectory, rebuilt.path, run.validationSeed}, run.inputs,
                        run.result.finished ? run.result.timeMs + kSearchTickDurationMs
                                            : run.result.timeMs);
    if (!simulation.error.empty()) {
        applied.status = simulation.error.rfind("loading the map", 0u) == 0u
                ? RunApplyStatus::MapFailed
                : RunApplyStatus::SimulationFailed;
        applied.message = (applied.status == RunApplyStatus::MapFailed
                                   ? "The map can't be built from this code: "
                                   : "The inputs can't be replayed: ") +
                simulation.error + ".";
        return applied;
    }
    applied.reached = simulation.result;
    if (simulation.result != run.result) {
        applied.status = RunApplyStatus::Differs;
        applied.message = "Replaying this run here doesn't reach the result it was shared with, so "
                          "it was not opened.";
        return applied;
    }
    applied.status = RunApplyStatus::Ready;
    return applied;
}

AppliedRun ApplyMapCode(const RunCode &run, const std::string &packDirectory, const std::string &mapsDirectory,
                        const std::atomic<bool> *cancelled) {
    AppliedRun applied;
    applied.validationSeed = run.validationSeed;
    if (!run.inputs.empty() || run.result.timeMs > kMapCodeLongestMs) {
        applied.status = RunApplyStatus::SimulationFailed;
        applied.message = "This code shares a run, not only its map.";
        return applied;
    }
    const RunCheck check = CheckRun(run, packDirectory, {cancelled, nullptr, {}});
    applied.status = check.status;
    applied.message = check.message;
    applied.reached = check.reached;
    if (check.status != RunApplyStatus::Ready) return applied;
    const RebuiltMap rebuilt = RebuildRunMap(run, mapsDirectory);
    if (!rebuilt.error.empty()) {
        applied.status = RunApplyStatus::MapFailed;
        applied.message = rebuilt.error;
    }
    applied.scenarioPath = rebuilt.path;
    return applied;
}

}  // namespace forevertas::share
