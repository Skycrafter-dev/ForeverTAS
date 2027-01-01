#include "conditions/condition_program.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"

#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace forevertas;

void Check(bool okay, const char *why) {
    if (!okay) throw std::runtime_error(why);
}

void Run(const char *packs, const char *replay, bool mutationWins, bool cumulative,
         bool multipleObjectives = false) {
    SearchRequest request{packs, replay};
    request.backend = PhysicsBackend::OptimizedCpu;
    request.parallelSampleCount = 1u;
    request.simulationHorizonMs = 1400u;
    request.baseInputCommands = ParseInputScript("0.00 press up").commands;
    const auto *const basic = FindSearchAlgorithm(kBasicBruteForceSearchId);
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    const auto *const evaluator = FindEvaluationTarget(
            cumulative ? kScriptedTargetEvaluationId : kVelocityEvaluationId);
    Check(basic && insertion && evaluator, "missing window state test algorithms");
    request.searchAlgorithm = {basic->id, basic->defaultSettings};
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    request.modifiers = {{insertion->id, insertion->defaultSettings}};
    auto &pass = request.modifiers.front().settings;
    pass["minTimeMs"] = pass["maxTimeMs"] = "760";
    pass["steerEnabled"] = "false";
    pass["brakeEnabled"] = "true";
    pass["brakeMinCount"] = pass["brakeMaxCount"] = "1";
    pass["brakeMaxHoldMs"] = "0";

    request.evaluationTarget = {evaluator->id, evaluator->defaultSettings};
    auto &target = request.evaluationTarget.settings;
    target["minTimeMs"] = target["maxTimeMs"] = "800";
    if (cumulative) target["script"] = "max car.speed";
    if (multipleObjectives) {
        target["maxTimeMs"] = "1000";
        target["script"] = "min race.time\nmax car.speed";
    }
    const auto condition = CompileConditionScript(mutationWins
            ? "once 1.20-1.23: input.brake = 1"
            : "always 1.20-1.23: input.brake = 0");
    Check(condition.program.has_value(), "invalid fixture window");
    request.condition = condition.program;

    bool sawLive = false;
    bool allLiveMatch = true;
    unsigned completedQualified = 0u;
    SearchRunControl bound;
    bound.iterationLimit = 3u;
    bound.sampleBestTimeline = false;
    bound.sampleImprovementTimelines = false;
    bound.liveChanged = [&](const SearchLiveUpdate &update) {
        sawLive = true;
        allLiveMatch &= update.bestEvaluationTimeMs == 800.0 && update.bestState.timeMs == 800u;
    };
    bound.attemptCompleted = [&](std::optional<std::uint64_t>,
                                 std::optional<SearchLiveUpdate> row) {
        if (!row) return;
        ++completedQualified;
        Check(row->winnerSource == (mutationWins ? SearchWinnerSource::Mutation : SearchWinnerSource::Baseline),
              "a failed late condition leaked a provisional scripted result");
        Check(row->bestEvaluationTimeMs == 800.0 && row->bestState.timeMs == 800u,
              "attempt details point at a later tick than their score");
    };
    const auto result = RunSearch(request, &bound);
    std::cout << (multipleObjectives ? "multiple objectives" : cumulative ? "custom" : "velocity") << ' '
              << (mutationWins ? "mutation" : "base") << ": score "
              << result.bestEvaluationTimeMs << ", state " << result.bestState.timeMs
              << ", snapshot " << result.bestSnapshot.View().timeMs << std::endl;
    Check(result.iterations == 3u && result.bestEvaluationTimeMs == 800.0 &&
          result.winnerSource == (mutationWins ? SearchWinnerSource::Mutation : SearchWinnerSource::Baseline),
          "Basic changed which runs qualify or their winning score time");
    const auto &snapshot = result.bestSnapshot.View();
    const auto &car = result.bestState.car;
    Check(result.bestState.timeMs == 800u && snapshot.timeMs == 800u &&
          snapshot.car.position.x == car.position.x && snapshot.car.position.y == car.position.y &&
          snapshot.car.position.z == car.position.z && snapshot.car.linearSpeed.x == car.linearSpeed.x &&
          snapshot.car.linearSpeed.y == car.linearSpeed.y && snapshot.car.linearSpeed.z == car.linearSpeed.z &&
          sawLive && allLiveMatch, "Basic published qualification state instead of scoring state");
    if (cumulative)
        Check(completedQualified != 0u, "no qualified attempt details were observed");
    if (multipleObjectives)
        Check(result.objectiveScores.size() == 2u && result.metricValues.size() == 2u &&
              result.metricValues[0] == 0.8, "mixed objective result lost its first-best time");
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    try {
        for (const bool cumulative : {true, false})
            for (const bool mutationWins : {true, false})
                Run(argv[1], argv[2], mutationWins, cumulative);
        for (const bool mutationWins : {true, false})
            Run(argv[1], argv[2], mutationWins, true, true);
        std::cout << "Basic late windows preserve score-state and snapshot for all six cases\n";
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
