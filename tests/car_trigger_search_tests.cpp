#include "conditions/condition_program.h"
#include "evaluators/distance_target_evaluator.h"
#include "mutations/input_event_formatter.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "replay_file_io.h"
#include "searches/algorithm_registry.h"
#include "searches/cuda_search_configuration.h"
#include "searches/pack_files.h"
#include "searches/release_search_features.h"
#include "searches/search_runner.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace {

using namespace forevertas;
using namespace forevervalidator;
using namespace forevervalidator::experimental;

constexpr std::uint32_t kAttempts = 12u;
constexpr std::uint32_t kTick = 10u;

void Check(bool okay, const char *description) {
    if (!okay) throw std::runtime_error(description);
}

template <class Result>
auto Require(Result result) {
    if (!result) throw std::runtime_error(result.Error().diagnostic);
    return std::move(result).Value();
}

struct Sample {
    std::uint64_t time;
    std::optional<double> distance;
    std::optional<double> chassisOnly;
};

struct Probe {
    std::vector<ParsedInputCommand> recorded;
    std::uint32_t slot = 0u;
    std::uint64_t pickup = 0u;
    std::uint64_t scored = 0u;
    double baseline = 0.0;
    double wheelDifference = 0.0;
};

Probe A12Probe(const char *packs, const char *replay) {
    Probe probe;
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = 22000;
    auto box = Require(CreatePhysicsSandbox(Require(OpenSearchPacks(packs)), options));
    const ReplayIdentity identity{replay};
    const auto bytes = Require(ReadReplayFileUtf8(replay, identity));
    Require(box.LoadReplay({bytes.data(), bytes.size()}, identity));
    auto recorded = ParseInputScript(ExtractReplayInputScript(packs, replay));
    Check(!recorded.error && !recorded.commands.empty(), "the A12 replay has no usable recorded input");
    const auto input = BuildInputScriptBaseline(Require(box.ReadInputs()), recorded.commands, kTick);
    Check(!input.error, "could not normalize the A12 inputs");
    Require(box.ReplaceInputs(input.events));
    probe.recorded = std::move(recorded.commands);
    auto scene = Require(box.ReadScene());
    const auto full = CarTriggerDistances::Prepare(scene);
    Check(scene.carWheelShapes[0] >= 0, "A12 vehicle's movable wheels are unavailable");
    std::vector<PhysicsSandboxEllipsoid> chassis;
    for (std::size_t s = 0u; s < scene.carEllipsoids.size(); ++s)
        if (std::find(scene.carWheelShapes.begin(), scene.carWheelShapes.end(), static_cast<std::int32_t>(s)) ==
                scene.carWheelShapes.end()) chassis.push_back(scene.carEllipsoids[s]);
    scene.carEllipsoids = std::move(chassis);
    scene.carWheelShapes.fill(-1);
    const auto withoutWheels = CarTriggerDistances::Prepare(scene);
    std::vector<PhysicsSandboxStateView> trace;
    trace.reserve(128u);
    for (int tick = 0; tick < 2200 && !probe.pickup; ++tick) {
        auto state = Require(box.AdvanceTicks(1u));
        for (const auto &event : state.acceptedCheckpointEvents) {
            if (event.finish) continue;
            probe.pickup = event.timeMs;
            probe.slot = event.checkpointSlot;
            break;
        }
        if (trace.size() == 128u) trace.erase(trace.begin());
        trace.push_back(std::move(state));
    }
    Check(probe.pickup > 600u && full->Has(static_cast<int>(probe.slot)), "A12 did not reach a real checkpoint");
    std::vector<Sample> samples;
    for (const auto &state : trace) {
        if (state.timeMs + 160u < probe.pickup || state.timeMs + 10u > probe.pickup) continue;
        const auto d = full->Measure(static_cast<int>(probe.slot), state);
        const auto chassisOnly = withoutWheels->Measure(static_cast<int>(probe.slot), state);
        samples.push_back({state.timeMs, d, chassisOnly});
    }
    for (const auto &sample : samples) {
        if (!sample.distance || *sample.distance < 0.15 || *sample.distance > 3.0) continue;
        probe.scored = sample.time;
        probe.baseline = *sample.distance;
        probe.wheelDifference = sample.chassisOnly ? *sample.chassisOnly - probe.baseline : 0.0;
    }
    Check(probe.scored != 0u, "could not find a pre-contact A12 score with a finite distance");
    Check(probe.wheelDifference > 1e-4, "A12 scoring fixture did not actually depend on the wheel pose");
    std::cout << std::setprecision(17) << "A12 checkpoint slot " << probe.slot + 1u
              << ", pickup " << probe.pickup << " ms, scoring " << probe.scored
              << " ms, shape distance " << probe.baseline << " m, chassis-only delta "
              << probe.wheelDifference << " m\n";
    for (const auto &row : samples) {
        std::cout << "probe " << row.time;
        if (row.distance) std::cout << " distance " << *row.distance;
        if (row.chassisOnly) std::cout << " chassis-only " << *row.chassisOnly;
        std::cout << '\n';
    }
    return probe;
}

SearchResult Full(const char *packs, const char *replay, const Probe &probe, std::string_view mode) {
    const PhysicsBackend backend =
            mode == "cuda" ? PhysicsBackend::Cuda :
            mode == "hip" ? PhysicsBackend::Hip :
            mode == "multi" ? PhysicsBackend::MultiThreadedCpu :
            mode == "reference" ? PhysicsBackend::Reference : PhysicsBackend::OptimizedCpu;
    SearchRequest request{packs, replay};
    request.backend = backend;
    request.parallelSampleCount = 4u;
    request.calibrateCudaParallelSampleCount = false;
    request.simulationHorizonMs = probe.pickup + 50u;
    request.baseInputCommands = probe.recorded;
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    const auto *const target = FindEvaluationTarget(kScriptedTargetEvaluationId);
    Check(insertion != nullptr && target != nullptr, "car-trigger smoke algorithms unavailable");
    auto pass = insertion->defaultSettings;
    pass["seed"] = "8413";
    pass["minTimeMs"] = std::to_string(probe.scored - 400u);
    pass["maxTimeMs"] = std::to_string(probe.scored - 70u);
    pass["steerMode"] = "absolute";
    pass["steerMinCount"] = pass["steerMaxCount"] = "1";
    pass["steerMinHoldMs"] = "60";
    pass["steerMaxHoldMs"] = "100";
    request.modifiers = {{insertion->id, pass}};
    auto scored = target->defaultSettings;
    scored["minTimeMs"] = scored["maxTimeMs"] = std::to_string(probe.scored);
    const std::string call = "distance(car, checkpoint(" + std::to_string(probe.slot) + "))";
    scored["script"] = "min " + call;
    request.evaluationTarget = {target->id, scored};
    auto compiled = CompileConditionScript(call + " < " + std::to_string(probe.baseline + 0.3));
    Check(compiled.program.has_value(), "car-to-trigger condition did not compile");
    request.condition = std::move(compiled.program);
    SearchRunControl bound;
    bound.iterationLimit = kAttempts;
    bound.sampleBestTimeline = false;
    bound.sampleImprovementTimelines = false;
    auto result = RunSearch(request, &bound);
    Check(result.iterations == kAttempts && result.bestEvaluationTimeMs == static_cast<double>(probe.scored)
          && !result.metricValues.empty() && std::isfinite(result.metricValues[0]),
          "car-to-trigger search did not return a bounded real A12 score");
    Check(result.metricValues[0] < probe.baseline + 0.3, "the native condition did not qualify the result");
    Check(result.winningIterationIndex == 4u && result.mutationImprovementCount == 2u,
          "A12 search did not preserve the two audited improvements and winning draw");
    const auto &car = result.bestState.car;
    std::cout << std::setprecision(17) << mode << ": 12 draws; winner "
              << (result.winningIterationIndex ? std::to_string(*result.winningIterationIndex) : "baseline")
              << ", " << result.mutationImprovementCount << " real improvements, distance " << result.metricValues[0]
              << ", pose (" << car.position.x << ',' << car.position.y << ',' << car.position.z << ')';
    std::cout << '\n' << FormatInputScript(result.bestInputs) << '\n';
    return result;
}

void EqualExact(const SearchResult &a, const SearchResult &b) {
    Check(a.winnerSource == b.winnerSource && a.winningIterationIndex == b.winningIterationIndex &&
          a.bestScore == b.bestScore && a.bestEvaluationTimeMs == b.bestEvaluationTimeMs &&
          a.metricValues == b.metricValues && a.bestState.car.position.x == b.bestState.car.position.x &&
          a.bestState.car.position.y == b.bestState.car.position.y && a.bestState.car.position.z == b.bestState.car.position.z &&
          std::equal(a.bestInputs.begin(), a.bestInputs.end(), b.bestInputs.begin(), b.bestInputs.end(), SameInputEvent),
          "car-trigger certified winner differed across exact devices");
}

}  // namespace

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    const std::string_view mode = argv[1];
    if (mode != "probe" && !release_search::kCarTriggerDistance) return 77;
    try {
        const auto probe = A12Probe(argv[2], argv[3]);
        if (mode == "probe") return 0;
        if (mode == "cpu") {
            const auto one = Full(argv[2], argv[3], probe, "optimized");
            EqualExact(one, Full(argv[2], argv[3], probe, "reference"));
            EqualExact(one, Full(argv[2], argv[3], probe, "multi"));
        } else if (mode == "rtx" || mode == "radeon") {
            EqualExact(Full(argv[2], argv[3], probe, "optimized"), Full(argv[2], argv[3], probe, mode == "rtx" ? "cuda" : "hip"));
        } else {
            return 2;
        }
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
