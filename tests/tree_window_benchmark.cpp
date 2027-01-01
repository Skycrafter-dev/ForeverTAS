#include "conditions/condition_program.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"

#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

int main(int argc, char **argv) {
    using namespace forevertas;
    if (argc != 7) return 2;
    try {
        const std::string_view goal = argv[1];
        const std::string_view condition = argv[2];
        if ((goal != "speed" && goal != "scripted") ||
            (condition != "none" && condition != "legacy")) return 2;
        const auto attempts = std::stoull(argv[5]);
        if (attempts == 0u || attempts > 4096u) return 2;
        SearchRequest request{argv[3], argv[4]};
        request.backend = PhysicsBackend::OptimizedCpu;
        request.parallelSampleCount = 1u;
        request.simulationHorizonMs = 2900;
        request.baseInputCommands = ParseInputScript("0.00 press up").commands;
        const auto *const tree = FindSearchAlgorithm("tree-search");
        if (!tree) throw std::runtime_error("missing Tree algorithm");
        request.searchAlgorithm = {tree->id, tree->defaultSettings};
        auto &search = request.searchAlgorithm.settings;
        search["segmentCount"] = "4";
        search["leafCount"] = "16";
        search["autoPromoteBest"] = "false";

        const auto *const insert = FindModifier(kInputInsertionModifierId);
        if (!insert) throw std::runtime_error("missing insertion pass");
        request.modifiers = {{insert->id, insert->defaultSettings}};
        auto &pass = request.modifiers.front().settings;
        pass["minTimeMs"] = "100";
        pass["maxTimeMs"] = "2300";
        pass["steerMinCount"] = "4";
        pass["steerMaxCount"] = "6";
        pass["steerMaxHoldMs"] = "120";
        pass["seed"] = "8413";

        const auto *const evaluator = FindEvaluationTarget(
                goal == "speed" ? kVelocityEvaluationId : kScriptedTargetEvaluationId);
        if (!evaluator) throw std::runtime_error("missing benchmark target");
        request.evaluationTarget = {evaluator->id, evaluator->defaultSettings};
        auto &target = request.evaluationTarget.settings;
        target["minTimeMs"] = "1000";
        target["maxTimeMs"] = "2700";
        if (goal == "scripted") target["script"] = "max abs(car.yaw - 1.57079632679)";
        if (condition == "legacy") {
            const auto checked = CompileConditionScript("car.speed >= 0");
            if (!checked.program) throw std::runtime_error("legacy condition failed to compile");
            request.condition = checked.program;
        }

        SearchRunControl bound;
        bound.iterationLimit = attempts;
        bound.sampleBestTimeline = false;
        bound.sampleImprovementTimelines = false;
        const auto started = std::chrono::steady_clock::now();
        const auto result = RunSearch(request, &bound);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        if (result.iterations != attempts || !(seconds > 0) || !std::isfinite(result.bestScore))
            throw std::runtime_error("did not complete the exact benchmark attempt count");
        std::ofstream out(argv[6], std::ios::binary);
        if (!out) throw std::runtime_error("can't write benchmark signature");
        out << result.iterations << ' ' << result.evaluatorCalls << ' '
            << result.totalMutationCount << ' ' << result.mutationImprovementCount << ' '
            << static_cast<int>(result.winnerSource) << ' '
            << result.winningIterationIndex.value_or(0u) << ' '
            << result.winningIterationIndex.has_value() << ' '
            << result.winningMutationCount << '\n'
            << std::hexfloat << result.bestScore << ' ' << result.bestEvaluationTimeMs << '\n'
            << result.objectiveScores.size();
        for (const auto score : result.objectiveScores) out << ' ' << score;
        out << '\n' << result.metricValues.size();
        for (const auto metric : result.metricValues) out << ' ' << metric;
        out << '\n' << result.bestInputs.size() << '\n';
        for (const auto &event : result.bestInputs) {
            out << event.timeMs << ' ' << static_cast<int>(event.action) << ' '
                << static_cast<int>(event.value.kind) << ' '
                << event.value.analog << ' ' << static_cast<int>(event.value.switchState) << '\n';
        }
        out.close();
        if (!out) throw std::runtime_error("benchmark signature was truncated");
        const double searchSeconds = std::chrono::duration<double>(result.elapsed).count();
        if (!(searchSeconds > 0) || searchSeconds > seconds) throw std::runtime_error("invalid search duration");
        std::cout << std::setprecision(12) << searchSeconds << ' ' << seconds << '\n';
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
