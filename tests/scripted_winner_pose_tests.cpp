#include "conditions/condition_program.h"
#include "diagnostics/diagnostics_log.h"
#include "evaluators/scripted_target_evaluator.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "searches/search_runner.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace forevertas;

namespace {
constexpr int kFirstMs = 500;
constexpr int kLastMs = 1570;
constexpr int kClippedMs = 1290;

void Check(bool valid, const char *why) {
    if (!valid) throw std::runtime_error(why);
}

SearchRequest MakeRequest(const char *packs, const char *replay, bool compound) {
    SearchRequest request{packs, replay};
    request.backend = PhysicsBackend::OptimizedCpu;
    request.validationSeed = 519033u;
    request.simulationHorizonMs = 1800u;
    const auto parsed = ParseInputScript("0.15 press up");
    Check(static_cast<bool>(parsed), "could not parse A12 throttle inputs");
    request.baseInputCommands = parsed.commands;
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    Check(insertion != nullptr, "missing input insertion modifier");
    request.modifiers = {{insertion->id, insertion->defaultSettings}};
    auto &pass = request.modifiers.front().settings;
    pass["minTimeMs"] = "0";
    pass["maxTimeMs"] = "140";
    pass["seed"] = "57";
    pass["steerEnabled"] = "false";
    pass["brakeEnabled"] = "false";
    pass["accelerateEnabled"] = "true";
    pass["accelerateMinCount"] = pass["accelerateMaxCount"] = "1";
    pass["accelerateMaxHoldMs"] = "120";
    request.evaluationTarget = {kScriptedTargetEvaluationId, DefaultScriptedTargetOptionSettings()};
    auto &target = request.evaluationTarget.settings;
    target["minTimeMs"] = std::to_string(kFirstMs);
    target["maxTimeMs"] = std::to_string(kLastMs);
    target["script"] = compound ? "max min(kmh(car.speed), 1)\nmax kmh(car.speed)"
                                : "max min(kmh(car.speed), 1)";
    if (compound) {
        auto parsedCondition = CompileConditionScript("always 1.30-1.40: input.accelerate = 1");
        Check(parsedCondition.program.has_value(), "could not parse tail condition");
        request.condition = std::move(parsedCondition.program);
    }
    return request;
}

using State = forevervalidator::experimental::PhysicsSandboxStateView;

auto Pose(const State &state) {
    return std::array{state.car.position.x, state.car.position.y, state.car.position.z,
                      state.car.rotationX, state.car.rotationY, state.car.rotationZ, state.car.rotationW,
                      state.car.linearSpeed.x, state.car.linearSpeed.y, state.car.linearSpeed.z};
}

auto Pose(const SearchTimelineFrame &frame) {
    return std::array{frame.positionX, frame.positionY, frame.positionZ,
                      frame.rotationX, frame.rotationY, frame.rotationZ, frame.rotationW,
                      frame.linearSpeedX, frame.linearSpeedY, frame.linearSpeedZ};
}

double Kmh(const SearchTimelineFrame &frame) {
    return 3.6 * std::hypot(static_cast<double>(frame.linearSpeedX),
                            static_cast<double>(frame.linearSpeedY),
                            static_cast<double>(frame.linearSpeedZ));
}

void AssertResult(const State &state, double timeMs, const SearchResult &result, bool compound) {
    Check(result.bestScore == 1.0 && timeMs == kFirstMs && state.timeMs == kFirstMs,
          "Custom primary score time and scoring state are not on the first plateau tick");
    const auto &frames = result.bestTimeline;
    const auto frameAt = [&](int timeMs) -> const SearchTimelineFrame & {
        const auto it = std::find_if(frames.begin(), frames.end(),
                                     [=](const auto &frame) { return frame.timeMs == timeMs; });
        Check(it != frames.end(), "winning-input replay is missing a scoring witness tick");
        return *it;
    };
    const auto &early = frameAt(kFirstMs);
    Check(Pose(state) == Pose(early) && Pose(result.bestSnapshot.View()) == Pose(early),
          "winner or snapshot pose does not match the first plateau tick on replay");
    Check(result.bestSnapshot.View().timeMs == kFirstMs && Kmh(early) > 1.0 &&
          Pose(frameAt(kLastMs)) != Pose(early), "fixture did not move after the first plateau tick");
    Check(result.metricValues.size() == (compound ? 2u : 1u) &&
          result.objectiveScores == result.metricValues && result.metricValues[0] == 1.0,
          "Custom metrics are not the full objective list");
    if (compound) {
        double latePeak = 0.0;
        for (const auto &frame : frames) {
            if (frame.timeMs >= kFirstMs && frame.timeMs <= kClippedMs)
                latePeak = std::max(latePeak, Kmh(frame));
        }
        Check(latePeak > Kmh(early) + 1.0 && Kmh(frameAt(kLastMs)) > latePeak + 1.0,
              "fixture does not distinguish early, limited-end and configured-end scores");
        Check(std::abs(result.metricValues[1] - latePeak) <= 1e-4,
              "full secondary objective lost its later score or ignored the shorter execution limit");
    }
}

void RequireSameResult(const SearchResult &a, const SearchResult &b) {
    Check(a.bestScore == b.bestScore && a.bestEvaluationTimeMs == b.bestEvaluationTimeMs &&
          a.winnerSource == b.winnerSource && a.winningIterationIndex == b.winningIterationIndex &&
          a.objectiveScores == b.objectiveScores && a.metricValues == b.metricValues &&
          Pose(a.bestState) == Pose(b.bestState) &&
          std::equal(a.bestInputs.begin(), a.bestInputs.end(), b.bestInputs.begin(), b.bestInputs.end(), SameInputEvent),
          "backends in the same family disagree on the actual winning inputs, score, or pose");
}

SearchResult RunOne(SearchRequest request, bool compound, PhysicsBackend backend,
                    std::uint32_t threads) {
    request.backend = backend;
    request.parallelSampleCount = threads;
    request.calibrateCudaParallelSampleCount = false;
    SearchRunControl control;
    control.iterationLimit = 12u;
    control.reuseLoadedSandbox = true;
    control.sampleBestTimeline = true;
    control.sampleImprovementTimelines = false;
    if (compound) control.evaluationEndTimeLimitMs = kClippedMs;
    auto result = RunSearch(request, &control);
    Check(result.iterations == *control.iterationLimit,
          "search did not complete the expected engine route or attempt count");
    AssertResult(result.bestState, result.bestEvaluationTimeMs, result, compound);
    std::cout << std::setprecision(17) << "Custom plateau " << (compound ? "two" : "one")
              << " " << PhysicsBackendId(backend) << " threads/batch=" << threads << ": first " << result.bestEvaluationTimeMs
              << " ms, snapshot " << result.bestSnapshot.View().timeMs << " ms, draws " << result.iterations
              << ", winning source " << (result.winnerSource == SearchWinnerSource::Mutation ? "mutation" : "base")
              << ", " << result.bestEvaluationDescription << std::endl;
    return result;
}

void Exercise(const char *packs, const char *replay, std::string_view mode, bool compound) {
    const auto request = MakeRequest(packs, replay, compound);
    const auto cpu = RunOne(request, compound, PhysicsBackend::OptimizedCpu, 1);
    if (mode == "cpu") {
        for (const char *const algorithm : {kTreeSearchId, kAdaptiveEscalationSearchId}) {
            SearchRequest tree = request;
            tree.searchAlgorithm = {algorithm, FindSearchAlgorithm(algorithm)->defaultSettings};
            tree.searchAlgorithm.settings["autoPromoteBest"] = "false";
            RunOne(tree, compound, PhysicsBackend::OptimizedCpu, 1);
            RunOne(tree, compound, PhysicsBackend::MultiThreadedCpu, 2);
        }
        RequireSameResult(cpu, RunOne(request, compound, PhysicsBackend::Reference, 1));
        RequireSameResult(cpu, RunOne(request, compound, PhysicsBackend::MultiThreadedCpu, 2));
    } else {
        const auto device = mode == "all-cuda" ? PhysicsBackend::Cuda : PhysicsBackend::Hip;
        RequireSameResult(cpu, RunOne(request, compound, device, 4));
    }
}
} // namespace

int main(int argc, char **argv) {
    if (argc != 3 && argc != 4) return 2;
    const std::string_view mode = argc == 4 ? argv[3] : "cpu";
    if (mode != "cpu" && mode != "all-cuda" && mode != "all-hip") return 2;
    diagnostics::UseLogFile(stderr);
    try {
        Exercise(argv[1], argv[2], mode, false);
        Exercise(argv[1], argv[2], mode, true);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
