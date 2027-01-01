#include "diagnostics/diagnostics_log.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace forevertas;

SearchResult Run(const char *packs, const char *replay, PhysicsBackend backend) {
    SearchRequest request{packs, replay};
    request.backend = backend;
    request.parallelSampleCount = IsGpuBackend(backend) ? 4u : 1u;
    request.calibrateCudaParallelSampleCount = false;
    request.simulationHorizonMs = 1550;
    request.baseInputCommands = ParseInputScript("0.00 press up").commands;
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    const auto *const evaluator = FindEvaluationTarget(kScriptedTargetEvaluationId);
    if (!insertion || !evaluator) throw std::runtime_error("missing test algorithms");

    request.modifiers = {{insertion->id, insertion->defaultSettings}};
    auto &pass = request.modifiers.front().settings;
    pass["seed"] = "8413";
    pass["minTimeMs"] = "100";
    pass["maxTimeMs"] = "450";
    pass["steerMode"] = "absolute";
    pass["steerMinCount"] = pass["steerMaxCount"] = "1";
    pass["steerMinHoldMs"] = "90";
    pass["steerMaxHoldMs"] = "130";

    request.evaluationTarget = {evaluator->id, evaluator->defaultSettings};
    auto &target = request.evaluationTarget.settings;
    target["minTimeMs"] = target["maxTimeMs"] = "1500";
    target["script"] = "max abs(car.yaw - 1.57079632679)";

    SearchRunControl bound;
    bound.iterationLimit = 12u;
    bound.sampleBestTimeline = false;
    bound.sampleImprovementTimelines = false;
    const auto result = RunSearch(request, &bound);
    if (result.iterations != 12u || !std::isfinite(result.bestScore))
        throw std::runtime_error("bounded insertion search did not complete");
    std::vector<std::int64_t> steeringTimes;
    std::vector<AnalogInputState> steeringValues;
    for (const auto &event : result.bestInputs) {
        if (event.action != SandboxInputAction::Steer) continue;
        steeringTimes.push_back(event.timeMs);
        steeringValues.push_back(event.value.analog);
    }
    if (!result.winningIterationIndex)
        throw std::runtime_error("there was no winning mutation");
    if ((steeringTimes.size() != 2u || steeringValues.back() != 0 ||
         steeringTimes.front() < 100 || steeringTimes.back() > 450 ||
         steeringTimes.back() - steeringTimes.front() < 90 ||
         steeringTimes.back() - steeringTimes.front() > 130))
        throw std::runtime_error("winning input trace did not hold and restore steering inside the range");
    std::cout << PhysicsBackendId(backend)
              << ": " << result.iterations
              << " draws, best @" << result.bestEvaluationTimeMs
              << " ms, score " << std::setprecision(17) << result.bestScore
              << ", winning draw " << *result.winningIterationIndex;
    std::cout << ", steering " << steeringValues.front() << " held " <<
            steeringTimes.front() << ".." << steeringTimes.back() << " ms";
    std::cout << '\n';
    return result;
}

void CheckSame(const SearchResult &reference, const SearchResult &other) {
    const auto sameBits = [](auto a, decltype(a) b) {
        return std::memcmp(&a, &b, sizeof(a)) == 0;
    };
    const auto sameVector = [&](const auto &a, const auto &b) {
        return sameBits(a.x, b.x) && sameBits(a.y, b.y) && sameBits(a.z, b.z);
    };
    if (!sameBits(reference.bestScore, other.bestScore) ||
        reference.bestEvaluationTimeMs != other.bestEvaluationTimeMs ||
        !sameVector(reference.bestState.car.position, other.bestState.car.position) ||
        !sameVector(reference.bestState.car.linearSpeed, other.bestState.car.linearSpeed) ||
        reference.winningIterationIndex != other.winningIterationIndex ||
        reference.bestInputs.size() != other.bestInputs.size() ||
        !std::equal(reference.bestInputs.begin(), reference.bestInputs.end(),
                    other.bestInputs.begin(), SameInputEvent))
        throw std::runtime_error("exact engines chose different insertion results");
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    const std::string_view mode = argv[1];
    if (mode != "cpu" && mode != "cuda" && mode != "hip") return 2;
    diagnostics::UseLogFile(stderr);
    try {
        const auto optimized = Run(argv[2], argv[3], PhysicsBackend::OptimizedCpu);
        if (mode == "cpu") {
            CheckSame(optimized, Run(argv[2], argv[3], PhysicsBackend::Reference));
            CheckSame(optimized, Run(argv[2], argv[3], PhysicsBackend::MultiThreadedCpu));
        } else {
            CheckSame(optimized, Run(argv[2], argv[3], mode == "cuda" ? PhysicsBackend::Cuda : PhysicsBackend::Hip));
        }
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
