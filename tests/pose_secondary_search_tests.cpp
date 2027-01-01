#include "evaluators/pose_target_evaluator.h"
#include "mutations/existing_event_perturbation_mutator.h"
#include "mutations/input_event_utils.h"
#include "searches/cuda_search_configuration.h"
#include "searches/search_runner.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {
using namespace forevertas;
using namespace forevervalidator::experimental;
using Mode = pose_secondary::Mode;

void Check(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}

PhysicsSandboxStateView State(float x, float speed, std::uint64_t time = 1500) {
    PhysicsSandboxStateView result;
    result.timeMs = time;
    result.car.position.x = x;
    result.car.linearSpeed.z = speed;
    result.car.rotationW = 1.0F;
    return result;
}

void Unit() {
    auto options = DefaultPoseTargetOptionSettings();
    options["rotationWeightPercent"] = "0";
    options["poseTolerance"] = "1.25";
    const auto atEdge = State(1.25F, 2.0F);
    const auto justOut = State(std::nextafter(1.25F, 2.0F), 400.0F);
    const auto betterPose = State(0.0F, 1.0F);
    auto legacy = options;
    for (const char *name : {"secondaryEnabled", "secondaryMode", "poseTolerance"})
        legacy.erase(name);
    const auto old = CreatePoseTargetEvaluator(legacy, 10u)->CreateSession()->Observe(std::nullopt, atEdge);
    const auto disabled = CreatePoseTargetEvaluator(options, 10u)->CreateSession()->Observe(std::nullopt, atEdge);
    Check(old && disabled && old->score == 1.25 && old->description == disabled->description &&
          old->score == disabled->score, "default-off pose changed the old run's score or text");
    options["secondaryEnabled"] = "true";
    options["secondaryMode"] = "speed";
    auto evaluate = [&] (const PhysicsSandboxStateView &state) {
        const auto score = CreatePoseTargetEvaluator(options, 10u)->CreateSession()->Observe(std::nullopt, state);
        Check(score.has_value(), "no pose score");
        return *score;
    };
    Check(evaluate(atEdge).score == -3.0 && evaluate(justOut).score > 1.25 &&
          evaluate(atEdge).score < evaluate(betterPose).score,
          "inclusive threshold, high-speed miss or feasible speed ordering is wrong");
    options["secondaryMode"] = "time";
    Check(evaluate(State(1.25F, 0.0F, 1400u)).score < evaluate(atEdge).score &&
          evaluate(justOut).score > 0.0, "earliest qualifying tick did not win");
    options["secondaryMode"] = "speed";
    options["rotationWeightPercent"] = "100";
    options["poseTolerance"] = "0";
    const auto turned = evaluate(State(2.0F, 3.0F));
    Check(turned.score == -4.0 && PoseSecondaryMetricFromRank(Mode::Speed, turned.score, 1500u) == 3.0,
          "rotation-only pose did not switch to speed");
    auto wrongAngle = State(5.0F, 999.0F);
    wrongAngle.car.rotationW = 0.0F;
    wrongAngle.car.rotationX = 1.0F;
    Check(evaluate(wrongAngle).score > 0.0, "a very fast tick incorrectly excused a missed pose");
    const auto device = BuildCudaEvaluator({kPoseTargetEvaluationId, options}, 10u);
    const auto *const shape = device ? std::get_if<PhysicsSandboxCudaPoseEvaluator>(&*device) : nullptr;
    Check(shape && shape->secondaryMode == Mode::Speed &&
          shape->secondaryTolerance == 0.0, "the native device descriptor lost the mode or tolerance");
    Check(pose_secondary::FromFlags(pose_secondary::Flags(Mode::Time)) == Mode::Time,
          "device flags do not round-trip");
    options["poseTolerance"] = "-1";
    Check(ValidatePoseTargetOptionSettings(options, 10u).has_value(), "negative tolerance accepted");
    options["poseTolerance"] = "inf";
    Check(ValidatePoseTargetOptionSettings(options, 10u).has_value(), "nonfinite tolerance accepted");
    options["poseTolerance"] = "0.1";
    options["secondaryMode"] = "point";
    Check(ValidatePoseTargetOptionSettings(options, 10u).has_value(), "an unknown second goal was accepted");
    std::puts("Legacy pose, exact threshold, ordering, rotation-only pose, and validation passed");
}

SearchRequest MakeRequest(const char *packs, const char *replay, const char *goal,
                          PhysicsBackend backend, bool qualify) {
    SearchRequest request(packs, replay);
    request.backend = backend;
    request.parallelSampleCount = IsGpuBackend(backend) ? 4u : 1u;
    request.calibrateCudaParallelSampleCount = false;
    request.simulationHorizonMs = 1600;
    request.baseInputCommands = ParseInputScript("0.00 press up\n1.48 press down\n1.49 rel down").commands;
    auto mutation = DefaultExistingEventPerturbationSettings();
    mutation["minTimeMs"] = "1480";
    mutation["maxTimeMs"] = "1490";
    mutation["minCount"] = mutation["maxCount"] = "1";
    mutation["maxTimeShiftMs"] = "0";
    mutation["toggleAccelerate"] = "false";
    mutation["toggleBrake"] = "true";
    request.modifiers = {{kExistingEventPerturbationModifierId, mutation}};
    auto target = DefaultPoseTargetOptionSettings();
    target["minTimeMs"] = "1490";
    target["maxTimeMs"] = "1510";
    target["secondaryEnabled"] = "true";
    target["secondaryMode"] = goal;
    target["poseTolerance"] = qualify ? "100000" : "0";
    request.evaluationTarget = {kPoseTargetEvaluationId, target};
    return request;
}

SearchResult Native(const char *packs, const char *replay, const char *goal,
                    PhysicsBackend backend, bool qualify) {
    const auto request = MakeRequest(packs, replay, goal, backend, qualify);
    SearchRunControl bound;
    bound.iterationLimit = 12u;
    bound.sampleBestTimeline = false;
    bound.sampleImprovementTimelines = false;
    const auto result = RunSearch(request, &bound);
    auto judge = CreatePoseTargetEvaluator(request.evaluationTarget.settings, 10u)->CreateSession();
    const auto sample = judge->Observe(std::nullopt, result.bestState);
    Check(result.iterations == 12u && std::isfinite(result.bestScore) &&
          sample && ((result.bestScore < 0.0) == qualify),
          "backend did not complete the expected pose qualification stage");
    Check(std::abs(sample->score - result.bestScore) <= 1e-8 * std::max(1.0, std::abs(result.bestScore)),
          "end-to-end score disagreed with its resulting exact physics state");
    if (qualify && std::string_view(goal) == "time")
        Check(result.bestEvaluationTimeMs == 1490.0, "earliest qualified native tick was not selected");
    std::printf("%s %s %s: rank %.12g, tick %.0f, %llu attempts\n",
                PhysicsBackendId(backend).data(), goal,
                qualify ? "qualified" : "missed", result.bestScore, result.bestEvaluationTimeMs,
                static_cast<unsigned long long>(result.iterations));
    return result;
}

void SameExact(const SearchResult &a, const SearchResult &b) {
    Check(a.winningIterationIndex == b.winningIterationIndex &&
          a.bestEvaluationTimeMs == b.bestEvaluationTimeMs &&
          std::abs(a.bestScore - b.bestScore) <= 1e-8 * std::max(1.0, std::abs(a.bestScore)) &&
          a.bestInputs.size() == b.bestInputs.size() &&
          std::equal(a.bestInputs.begin(), a.bestInputs.end(), b.bestInputs.begin(), SameInputEvent),
          "native exact engines chose different poses");
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 2 && argc != 4) return 2;
    const std::string_view mode = argv[1];
    if (mode != "unit" && mode != "cpu" && mode != "cuda" && mode != "hip") return 2;
    if ((mode == "unit") != (argc == 2)) return 2;
    try {
        Unit();
        if (mode == "unit") return 0;
        for (const char *goal : {"speed", "time"}) {
            for (const bool qualify : {true, false}) {
                const auto optimized = Native(argv[2], argv[3], goal, PhysicsBackend::OptimizedCpu, qualify);
                if (mode == "cpu") {
                    SameExact(optimized, Native(argv[2], argv[3], goal, PhysicsBackend::Reference, qualify));
                } else {
                    const auto device = mode == "cuda" ? PhysicsBackend::Cuda : PhysicsBackend::Hip;
                    SameExact(optimized, Native(argv[2], argv[3], goal, device, qualify));
                }
            }
        }
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
