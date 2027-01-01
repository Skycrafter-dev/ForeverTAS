#include "evaluators/velocity_evaluator.h"
#include "mutations/existing_event_perturbation_mutator.h"
#include "mutations/replay_input_script.h"
#include "searches/search_runner.h"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
using namespace forevertas;

// The scored times. A rear wheel's bounce at 2.5 to 2.7 s then splits this drive in two: it is 0.11 m/s
// faster at 2.99 s in 27 of 100 runs that start 1 ulp aside.
constexpr std::int64_t kFirstMs = 1000, kLastMs = 2400;

double Speed(const SearchTimelineFrame &frame) {
    const double x = frame.linearSpeedX, y = frame.linearSpeedY, z = frame.linearSpeedZ;
    return std::sqrt((x * x + y * y) + z * z);
}

// Independent enumeration of the physical replay's eligible score windows.
std::pair<double, std::int64_t> ExpectedScore(
        const std::vector<SearchTimelineFrame> &timeline, unsigned ticks) {
    double score = -std::numeric_limits<double>::infinity();
    std::int64_t when = -1;
    for (std::size_t end = ticks - 1u; end < timeline.size(); ++end) {
        const std::size_t start = end + 1u - ticks;
        if (timeline[start].timeMs < kFirstMs || timeline[end].timeMs > kLastMs ||
            timeline[end].timeMs - timeline[start].timeMs != 10 * static_cast<std::int64_t>(ticks - 1u)) continue;
        const double first = Speed(timeline[start]);
        double minimum = first;
        for (std::size_t i = start + 1u; i <= end; ++i) minimum = std::min(minimum, Speed(timeline[i]));
        if (minimum >= first * 0.9 && minimum > score) {
            score = minimum;
            when = timeline[end].timeMs;
        }
    }
    return {score, when};
}

void CheckBackend(SearchRequest request, PhysicsBackend backend) {
    request.backend = backend;
    request.parallelSampleCount = IsGpuBackend(backend) ? 4u : 1u;
    request.calibrateCudaParallelSampleCount = false;
    auto &velocity = request.evaluationTarget.settings;
    SearchRunControl control;
    control.iterationLimit = 4;
    control.sampleBestTimeline = true;
    for (const unsigned ticks : {1u, 3u}) {
        velocity["holdTicks"] = std::to_string(ticks);
        const auto result = RunSearch(request, &control);
        const auto [expected, when] = ExpectedScore(result.bestTimeline, ticks);
        if (!std::isfinite(expected) || std::abs(result.bestScore - expected) > 1e-8 ||
            result.bestEvaluationTimeMs != static_cast<double>(when) ||
            result.bestState.timeMs != static_cast<std::uint64_t>(when) ||
            result.iterations != 4u ||
            (ticks > 1u && result.bestEvaluationDescription.find("Sustained velocity") == std::string::npos))
            throw std::runtime_error(std::string(PhysicsBackendId(backend)) + " score disagreed with the physical trace: " +
                                     std::to_string(result.bestScore) + " vs " + std::to_string(expected) +
                                     " with " + std::to_string(ticks) + " ticks; " + result.bestEvaluationDescription);
        std::cout << PhysicsBackendId(backend)
                  << " ticks=" << ticks << " score=" << result.bestScore
                  << " confirmation=" << result.bestState.timeMs << " ms";
        std::cout << '\n';
    }
    // A window of one tick at the horizon cannot confirm even a valid car state.
    velocity["minTimeMs"] = velocity["maxTimeMs"] = "3000";
    velocity["holdTicks"] = "2";
    control.sampleBestTimeline = false;
    try {
        RunSearch(request, &control);
        throw std::runtime_error("unconfirmed horizon event was accepted");
    } catch (const std::runtime_error &error) {
        if (std::string(error.what()) != "no iteration satisfied the selected evaluation target") throw;
    }
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 3 && argc != 4) return 2;
    try {
        const std::string mode = argc == 4 ? argv[3] : "cpu";
        SearchRequest request(argv[1], argv[2]);
        request.simulationHorizonMs = 3000;
        request.baseInputCommands = ParseInputScript("0.00 press up\n2.99 steer 0").commands;
        auto mutation = DefaultExistingEventPerturbationSettings();
        mutation["minTimeMs"] = "0";
        mutation["maxTimeMs"] = "2990";
        mutation["maxTimeShiftMs"] = "0";
        mutation["steerDeltaMin"] = mutation["steerDeltaMax"] = "1";
        mutation["toggleAccelerate"] = mutation["toggleBrake"] = "false";
        request.modifiers = {{kExistingEventPerturbationModifierId, mutation}};
        auto velocity = DefaultVelocityOptionSettings();
        velocity["minTimeMs"] = std::to_string(kFirstMs);
        velocity["maxTimeMs"] = std::to_string(kLastMs);
        velocity["holdDropPercent"] = "10";
        request.evaluationTarget = {kVelocityEvaluationId, velocity};
        if (mode == "cpu") {
            CheckBackend(request, PhysicsBackend::Reference);
            CheckBackend(request, PhysicsBackend::OptimizedCpu);
        } else if (mode == "cuda" || mode == "hip") {
            CheckBackend(request, mode == "cuda" ? PhysicsBackend::Cuda : PhysicsBackend::Hip);
        } else {
            throw std::runtime_error("unknown test backend");
        }
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
