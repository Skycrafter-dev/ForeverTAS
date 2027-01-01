#include "evaluators/velocity_evaluator.h"
#include "mutations/existing_event_perturbation_mutator.h"
#include "replay_file_io.h"
#include "searches/result_input_script.h"
#include "searches/search_runner.h"
#include "searches/tree_search.h"

#include <forevervalidator/native.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string_view>

namespace {
using namespace forevertas;
using namespace forevervalidator;
using namespace forevervalidator::experimental;
constexpr std::uint32_t kTick = 10u;
constexpr std::uint32_t kHorizon = 2500u;
constexpr std::uint64_t kAttempts = 6u;

void Check(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}

template <typename Result>
auto Take(Result result) {
    if (!result) throw std::runtime_error(result.Error().diagnostic);
    return std::move(result).Value();
}

bool HasGas(const std::vector<SandboxInputEvent> &events) {
    return std::any_of(events.begin(), events.end(), [](const auto &event) {
        return event.action == SandboxInputAction::Gas;
    });
}

SearchRequest Fixture(const char *packs, const char *replay, PhysicsBackend backend) {
    SearchRequest request(packs, replay);
    request.backend = backend;
    request.simulationHorizonMs = kHorizon;
    request.parallelSampleCount = 1u;
    // A one-tick baseline tap: toggling it beats the base, and the next
    // original release ends it even on a backend which restores the
    // changed segment internally before the following original input.
    request.baseInputCommands = ParseInputScript("0.00 press up\n1.48 press down\n1.49 rel down").commands;
    auto tree = DefaultTreeSearchOptionSettings();
    tree["segmentCount"] = "2";
    tree["branchedSegmentCount"] = "1";
    tree["leafCount"] = "2";
    request.searchAlgorithm = {kTreeSearchId, tree};
    auto change = DefaultExistingEventPerturbationSettings();
    change["minTimeMs"] = "1480";
    change["maxTimeMs"] = "1490";
    change["minCount"] = "1";
    change["maxCount"] = "1";
    change["maxTimeShiftMs"] = "0";
    change["toggleAccelerate"] = "false";
    change["toggleBrake"] = "true";
    request.modifiers = {{kExistingEventPerturbationModifierId, change}};
    auto target = DefaultVelocityOptionSettings();
    target["minTimeMs"] = "1500";
    target["maxTimeMs"] = "1500";
    request.evaluationTarget = {kVelocityEvaluationId, target};
    return request;
}

struct Frame {
    std::uint64_t time = 0;
    float gas = 0, brake = 0, steer = 0;
    std::array<float, 3> position{}, velocity{}, rotationSpeed{};
    std::array<float, 4> rotation{};
    std::uint32_t checkpoints = 0, respawns = 0;
    bool operator==(const Frame &other) const {
        return time == other.time && gas == other.gas && brake == other.brake &&
               steer == other.steer && position == other.position && velocity == other.velocity &&
               rotationSpeed == other.rotationSpeed && rotation == other.rotation &&
               checkpoints == other.checkpoints && respawns == other.respawns;
    }
};
std::array<float, 3> Vec(const Vector3 &v) { return {v.x, v.y, v.z}; }

std::vector<Frame> Trace(const char *packs, const char *path,
                         const std::vector<SandboxInputEvent> &inputs) {
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.tickDurationMs = kTick;
    options.simulationHorizonMs = kHorizon;
    auto sandbox = Take(CreatePhysicsSandbox(Take(OpenInstalledPackDirectory(packs)), options));
    const ReplayIdentity identity{path};
    const auto bytes = Take(ReadReplayFileUtf8(path, identity));
    Take(sandbox.LoadScenario({bytes.data(), bytes.size()}, identity));
    Take(sandbox.ReplaceInputs(inputs));
    std::vector<Frame> trace;
    for (std::uint32_t i = 0; i < kHorizon / kTick; ++i) {
        const auto s = Take(sandbox.AdvanceTicks(1u));
        trace.push_back({s.timeMs, s.accelerate, s.brake, s.steering,
                         Vec(s.car.position), Vec(s.car.linearSpeed), Vec(s.car.angularSpeed),
                         {s.car.rotationX,s.car.rotationY,s.car.rotationZ,s.car.rotationW},
                         s.checkpointsCollected, s.respawnCount});
    }
    return trace;
}

struct Proof {
    double score;
    double at;
    std::vector<Frame> trace;
};

Proof Verify(const char *packs, const char *path, PhysicsBackend backend,
             const char *label) {
    const auto request = Fixture(packs, path, backend);
    SearchRunControl justBase;
    justBase.iterationLimit = 0u;
    justBase.sampleBestTimeline = false;
    justBase.sampleImprovementTimelines = false;
    const auto base = RunSearch(request, &justBase);
    Check(!HasGas(base.bestInputs), "the base fixture was not gas-free");

    SearchRunControl search = justBase;
    search.iterationLimit = kAttempts;
    std::atomic<bool> acceptedGas{false};
    std::atomic<unsigned> accepted{0u};
    const auto examine = [&](const SearchLiveUpdate &update) {
        if (update.winnerSource != SearchWinnerSource::Baseline) {
            ++accepted;
            if (HasGas(update.bestInputs)) acceptedGas.store(true);
        }
    };
    search.liveChanged = examine;
    search.attemptCompleted = [&](auto, const auto &update) { if (update) examine(*update); };
    const auto found = RunSearch(request, &search);
    Check(found.iterations == kAttempts, "the search did not complete its bounded segment attempts");
    Check(found.bestScore > base.bestScore && found.winningIterationIndex &&
          found.winnerSource != SearchWinnerSource::Baseline, "no segment mutation beat the base");
    Check(!acceptedGas && !HasGas(found.bestInputs), "a gas-free segmented search produced Gas");

    const std::string text = FormatResultInputScript(found.bestInputs, request.evaluationTarget.id, found.bestState);
    const auto parsed = ParseInputScript(text);
    Check(static_cast<bool>(parsed), "could not parse the result's text");
    Check(std::none_of(parsed.commands.begin(), parsed.commands.end(), [](const auto &command) {
        return command.action == SandboxInputAction::Gas;
    }), "the gas-free winner exported a Gas line");
    const auto rebuilt = BuildInputScriptBaseline(found.bestInputs, parsed.commands, kTick);
    Check(static_cast<bool>(rebuilt), "could not rebuild the text input events");
    auto trace = Trace(packs, path, found.bestInputs);
    Check(trace == Trace(packs, path, rebuilt.events), "the exported script changed effective controls or replay physics");
    const auto restores = std::count_if(found.bestInputs.begin(), found.bestInputs.end(), [](const auto &event) {
        return event.timeMs % kTick != 0 &&
               (event.action == SandboxInputAction::Accelerate || event.action == SandboxInputAction::Brake);
    });
    std::printf("%s: winner %llu, score %.9f, time %.0f, %u reports, %zu identical round-trip ticks, %zu off-tick pedal events, no Gas\n",
                label, static_cast<unsigned long long>(*found.winningIterationIndex),
                found.bestScore, found.bestEvaluationTimeMs, accepted.load(), trace.size(),
                static_cast<std::size_t>(restores));
    return {found.bestScore, found.bestEvaluationTimeMs, std::move(trace)};
}

void Compare(const Proof &base, const Proof &tested, const char *name) {
    if (std::abs(base.score - tested.score) > 1e-5 || base.at != tested.at || base.trace != tested.trace) {
        std::fprintf(stderr, "%s vs Optimized CPU: %.9f @ %.0f vs %.9f @ %.0f\n",
                     name, tested.score, tested.at, base.score, base.at);
        throw std::runtime_error("segmented winner, time, or effective inputs differed from Optimized CPU");
    }
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    const std::string_view mode = argv[1];
    if (mode != "cpu" && mode != "cuda" && mode != "hip") return 2;
    try {
        const auto cpu = Verify(argv[2], argv[3], PhysicsBackend::OptimizedCpu, "Optimized CPU");
        if (mode != "cpu") {
            const auto backend = mode == "cuda" ? PhysicsBackend::Cuda : PhysicsBackend::Hip;
            const auto gpu = Verify(argv[2], argv[3], backend, argv[1]);
            Compare(cpu, gpu, argv[1]);
        }
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "digital segment proof failed: %s\n", error.what());
        return 1;
    }
}
