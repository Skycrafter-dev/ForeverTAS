#include "searches/release_search_features.h"
#include "conditions/condition_program.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace forevertas;

void Check(bool valid, const char *why) {
    if (!valid) throw std::runtime_error(why);
}

SearchRequest Request(const char *packs, const char *replay, const char *search, bool cumulative) {
    SearchRequest request{packs, replay};
    request.backend = PhysicsBackend::OptimizedCpu;
    request.simulationHorizonMs = 1700u;
    request.baseInputCommands = ParseInputScript("0.90 press up").commands;
    const auto *const strategy = FindSearchAlgorithm(search);
    const auto *const pass = FindModifier(kInputInsertionModifierId);
    const auto *const target = FindEvaluationTarget(
            cumulative ? kScriptedTargetEvaluationId : kVelocityEvaluationId);
    Check(strategy && pass && target, "missing algorithms in the last-improvement fixture");
    request.searchAlgorithm = {strategy->id, strategy->defaultSettings};
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    if (request.searchAlgorithm.id == kTreeSearchId) {
        request.searchAlgorithm.settings["leafCount"] = "2";
        request.searchAlgorithm.settings["segmentCount"] = "2";
    }
    request.modifiers = {{pass->id, pass->defaultSettings}};
    auto &modifier = request.modifiers.front().settings;
    modifier["minTimeMs"] = "10";
    modifier["maxTimeMs"] = "890";
    modifier["steerEnabled"] = "false";
    modifier["brakeEnabled"] = "false";
    modifier["accelerateEnabled"] = "true";
    modifier["accelerateMinCount"] = modifier["accelerateMaxCount"] = "1";
    modifier["accelerateMaxHoldMs"] = "800";
    request.evaluationTarget = {target->id, target->defaultSettings};
    auto &settings = request.evaluationTarget.settings;
    settings["minTimeMs"] = "1200";
    settings["maxTimeMs"] = cumulative ? "1250" : "1200";
    if (cumulative) settings["script"] = "min race.time\nmax car.speed";
    return request;
}

void Conditions(SearchRequest &request, const std::string &text) {
    auto parsed = CompileConditionScript(text);
    if (!parsed.program) throw std::runtime_error(parsed.error.value_or("no compiled conditions"));
    request.condition = std::move(parsed.program);
}

SearchRunControl Bounded() {
    SearchRunControl bound;
    bound.iterationLimit = 32u;
    bound.sampleBestTimeline = false;
    bound.sampleImprovementTimelines = false;
    bound.reuseLoadedSandbox = true;
    return bound;
}

double Speed(const forevervalidator::experimental::PhysicsSandboxStateView &view) {
    const auto &v = view.car.linearSpeed;
    return std::hypot(v.x, v.y, v.z);
}

void Exercise(const char *packs, const char *replay, const char *strategy, bool cumulative) {
    auto request = Request(packs, replay, strategy, cumulative);
    const auto base = EvaluateBaseline(request);
    Check(base && base->bestEvaluationTimeMs == 1200, "missing fixture base score");
    Conditions(request, cumulative ? "car.speed > last_improvement.speed\nalways 1.30-1.40: input.accelerate = 1"
                                   : "car.speed > last_improvement.speed");
    const auto preview = PreviewAttempts(request, 8);
    Check(preview.base.sample && preview.base.sample->timeMs == 1200 &&
          preview.base.sample->score == base->bestScore, "preview did not seed from the real base");
    unsigned scoredPreview = 0u;
    for (const auto &attempt : preview.attempts) scoredPreview += attempt.sample.has_value();
    Check(scoredPreview > 0u, "preview ignored the base reference and never scored an attempt");
    const auto baseWithReference = EvaluateBaseline(request);
    Check(baseWithReference && baseWithReference->bestScore == base->bestScore,
          "evaluating base with a dynamic rule changed its score");

    auto bound = Bounded();
    std::vector<double> accepted;
    Check(baseWithReference->bestState.timeMs == 1200u, "base reference points at a later tick");
    double threshold = Speed(baseWithReference->bestState);
    std::uint64_t lastCount = 0u;
    bound.liveChanged = [&](const SearchLiveUpdate &update) {
        if (update.mutationImprovementCount == lastCount) return;
        Check(update.mutationImprovementCount == lastCount + 1u,
              "an accepted improvement was skipped by live reporting");
        Check(update.winnerSource == SearchWinnerSource::Mutation &&
              update.bestEvaluationTimeMs == 1200.0 && update.bestState.timeMs == 1200u,
              "accepted scoring snapshot is not the scored frame");
        const auto speed = Speed(update.bestState);
        Check(speed > threshold, "published improvement did not beat the last accepted car field");
        lastCount = update.mutationImprovementCount;
        threshold = speed;
        accepted.push_back(speed);
    };
    const auto best = RunSearch(request, &bound);
    std::cout << strategy << (cumulative ? " custom+late guard" : " velocity") << ": base "
              << Speed(baseWithReference->bestState) << ", accepted";
    for (const double value : accepted) std::cout << ' ' << value;
    std::cout << ", final score tick " << best.bestState.timeMs << std::endl;
    Check(accepted.size() >= 2u && best.bestSnapshot.View().timeMs == 1200u &&
          Speed(best.bestState) == threshold, "fixture did not advance an accepted reference twice");

    if (!cumulative) {
        Conditions(request, "car.speed < last_improvement.speed");
        auto negatives = Bounded();
        const auto blocked = RunSearch(request, &negatives);
        Check(blocked.winnerSource == SearchWinnerSource::Baseline && blocked.mutationImprovementCount == 0,
              "higher-speed winners were published despite the dynamic comparison rejecting them");
    }
}

void ExerciseHeight(const char *packs, const char *replay) {
    auto request = Request(packs, replay, kBasicBruteForceSearchId, true);
    request.evaluationTarget.settings["script"] = "max car.y";
    request.evaluationTarget.settings["maxTimeMs"] = "1200";
    Conditions(request, "car.y > last_improvement.y");
    const auto base = EvaluateBaseline(request);
    Check(base && base->bestEvaluationTimeMs == 1200.0, "could not seed actual height comparison");
    float height = base->bestState.car.position.y;
    auto bound = Bounded();
    std::uint64_t lastCount = 0u;
    std::vector<float> accepted;
    bound.liveChanged = [&](const SearchLiveUpdate &update) {
        if (update.mutationImprovementCount == lastCount) return;
        const float y = update.bestState.car.position.y;
        Check(y > height, "the native search published a non-increasing car height");
        height = y;
        lastCount = update.mutationImprovementCount;
        accepted.push_back(y);
    };
    const auto result = RunSearch(request, &bound);
    std::cout << "car.y > last_improvement.y: base " << base->bestState.car.position.y << ", accepted";
    for (const float value : accepted) std::cout << ' ' << value;
    std::cout << std::endl;
    Check(!accepted.empty() && result.bestState.car.position.y == height,
          "native height condition did not accept a valid higher scoring frame");
}

void GateAndMissingBase(const char *packs, const char *replay) {
    auto request = Request(packs, replay, kBasicBruteForceSearchId, false);
    Conditions(request, "car.y > last_improvement.y\ncar.rpm < -1");
    Check(!EvaluateBaseline(request), "a missing independent base score must be visible");
    auto bound = Bounded();
    try {
        (void)RunSearch(request, &bound);
        throw std::logic_error("accepted a search without a base reference");
    } catch (const std::invalid_argument &error) {
        Check(std::string(error.what()).find("base run has no score") != std::string::npos,
              "unexpected error for missing base");
    }
    // The feature gate is independent of hardware availability: Basic supports
    // one ordered local candidate sequence on each engine.
    for (const auto backend : {PhysicsBackend::Reference, PhysicsBackend::OptimizedCpu,
                              PhysicsBackend::MultiThreadedCpu, PhysicsBackend::Cuda, PhysicsBackend::Hip}) {
        request.backend = backend;
        Check(LastImprovementSearchRestriction(request) == nullptr,
              "local Basic backend rejected a last-improvement condition");
    }
    // Every search, target and window, on one device or several.
    Check(RequestUsesExtendedSearchFamily(request), "the ordered device pool lost last-improvement support");
    for (const char *strategy : {kBasicBruteForceSearchId, kTreeSearchId, kAdaptiveEscalationSearchId}) {
        for (const char *target : {kVelocityEvaluationId, kScriptedTargetEvaluationId}) {
            request.searchAlgorithm.id = strategy;
            request.evaluationTarget.id = target;
            Conditions(request, "car.y > last_improvement.y\nalways 1.30-1.40: input.accelerate = 1");
            request.remoteDevice.clear();
            Check(!LastImprovementSearchRestriction(request) && !LastImprovementSearchRestriction(request, true),
                  "a search was refused last-improvement conditions");
            request.remoteDevice = "non-local-test-worker";
            Check(!LastImprovementSearchRestriction(request), "a room's search was refused last-improvement conditions");
            Conditions(request, "car.y > last_improvement.y\ntime_since(last_improvement.time) > 1");
            Check(LastImprovementSearchRestriction(request) != nullptr,
                  "several computers' clocks were mixed with the last improvement's car");
            request.remoteDevice.clear();
            Check(!LastImprovementSearchRestriction(request), "this computer's own clock was refused");
        }
    }
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    try {
        if (!release_search::kLastImprovementCar) {
            auto request = Request(argv[1], argv[2], kBasicBruteForceSearchId, false);
            Conditions(request, "car.y > last_improvement.y");
            try {
                (void)EvaluateBaseline(request);
            } catch (const std::invalid_argument &error) {
                Check(std::string_view(error.what()) == release_search::kLastCarNotice,
                      "the saved dynamic condition was not visibly held");
                return 0;
            }
            throw std::logic_error("accepted a held feature");
        }
        Exercise(argv[1], argv[2], kBasicBruteForceSearchId, false);
        Exercise(argv[1], argv[2], kTreeSearchId, false);
        Exercise(argv[1], argv[2], kBasicBruteForceSearchId, true);
        Exercise(argv[1], argv[2], kTreeSearchId, true);
        Exercise(argv[1], argv[2], kAdaptiveEscalationSearchId, false);
        ExerciseHeight(argv[1], argv[2]);
        GateAndMissingBase(argv[1], argv[2]);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
