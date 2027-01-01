#include "diagnostics/diagnostics_log.h"
#include "evaluators/scripted_target_evaluator.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "searches/release_search_features.h"
#include "searches/search_runner.h"

#include <algorithm>
#include <iomanip>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace forevertas;

void Check(bool ok, const char *label) {
    if (!ok) throw std::runtime_error(label);
}

SearchRequest Base(const char *packs, const char *replay) {
    SearchRequest request{packs,replay};
    request.backend = PhysicsBackend::OptimizedCpu;
    request.simulationHorizonMs = 14400u;
    request.validationSeed = 519033u;
    auto parsed = ParseInputScript(ExtractReplayInputScript(packs,replay));
    Check(static_cast<bool>(parsed), "read the actual Stunts replay inputs");
    request.baseInputCommands = std::move(parsed.commands);
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    request.modifiers = {{insertion->id,insertion->defaultSettings}};
    auto &pass = request.modifiers.front().settings;
    pass["minTimeMs"] = "13790";
    pass["maxTimeMs"] = "14270";
    pass["seed"] = "57";
    pass["steerEnabled"] = "false";
    pass["accelerateEnabled"] = "false";
    pass["brakeEnabled"] = "true";
    pass["brakeMinCount"] = pass["brakeMaxCount"] = "1";
    pass["brakeMaxHoldMs"] = "120";
    request.evaluationTarget = {kScriptedTargetEvaluationId,DefaultScriptedTargetOptionSettings()};
    request.evaluationTarget.settings["script"] = "max car.points * 2 + race.stunts";
    request.evaluationTarget.settings["minTimeMs"] = "13790";
    request.evaluationTarget.settings["maxTimeMs"] = "14380";
    request.condition = CompileConditionScript(
            "always 0.1-0.2: car.points = 0\nonce 13.79-14.38: race.stunts > 2\ncar.points > 2").program;
    Check(request.condition.has_value(),"compile plain, Always, Once Stunts expressions");
    return request;
}

SearchResult Search(SearchRequest req, PhysicsBackend backend, std::uint32_t workers,
        std::uint64_t attempts, const char *name) {
    req.backend = backend;
    req.parallelSampleCount = workers;
    req.calibrateCudaParallelSampleCount = false;
    Check(!StuntPointsSearchRestriction(req),"local supported Stunts expression route was refused");
    SearchRunControl bound;
    bound.iterationLimit = attempts;
    bound.sampleBestTimeline = false;
    bound.sampleImprovementTimelines = false;
    auto result = RunSearch(req,&bound);
    if (result.iterations != attempts || !(result.bestScore > 2.0) ||
        result.metricValues != std::vector<double>{result.bestScore} ||
        !result.bestState.stuntsScore || result.bestScore != 3.0 * *result.bestState.stuntsScore) {
        throw std::runtime_error(std::string(name) + " did not return a genuine live score: " +
                result.bestEvaluationDescription);
    }
    Check(static_cast<double>(result.bestState.timeMs) == result.bestEvaluationTimeMs &&
          result.bestSnapshot.View().timeMs == result.bestState.timeMs,
          "Stunts pose and snapshot do not belong to the primary scoring tick");
    std::cout << std::setprecision(17) << name << ": " << result.iterations
              << " draws, certified score " << result.bestScore
              << " (" << *result.bestState.stuntsScore << " live points)"
              << " at " << result.bestEvaluationTimeMs << " ms; winner ";
    if (result.winningIterationIndex) std::cout << *result.winningIterationIndex;
    else std::cout << "base";
    std::cout << '\n';
    return result;
}

void Equal(const SearchResult &a, const SearchResult &b) {
    const auto &p = a.bestState.car.position;
    const auto &q = b.bestState.car.position;
    const bool pose = p.x==q.x && p.y==q.y && p.z==q.z;
    const auto input = std::mismatch(a.bestInputs.begin(),a.bestInputs.end(),
                                    b.bestInputs.begin(),b.bestInputs.end(),SameInputEvent);
    const bool sameInputs = input.first==a.bestInputs.end() && input.second==b.bestInputs.end();
    if (a.bestScore!=b.bestScore || a.bestEvaluationTimeMs!=b.bestEvaluationTimeMs ||
        a.winnerSource!=b.winnerSource || a.winningIterationIndex!=b.winningIterationIndex ||
        a.bestState.stuntsScore!=b.bestState.stuntsScore ||
        a.metricValues!=b.metricValues || a.objectiveScores!=b.objectiveScores ||
        !pose || !sameInputs) {
        const auto writeInput = [](const auto &it, const auto &end) {
            if (it==end) {
                std::cerr << " end";
            } else {
                std::cerr << " [time " << it->timeMs << " action " << static_cast<int>(it->action)
                          << " value kind " << static_cast<int>(it->value.kind)
                          << " switch " << static_cast<int>(it->value.switchState)
                          << " analog " << it->value.analog << ']';
            }
        };
        std::cerr << std::setprecision(17) << "Stunts parity: score " << a.bestScore << '/' << b.bestScore
                  << " time " << a.bestEvaluationTimeMs << '/' << b.bestEvaluationTimeMs
                  << " sampled time " << a.bestState.timeMs << '/' << b.bestState.timeMs
                  << " winners " << static_cast<std::uint32_t>(a.winnerSource) << '/'
                  << static_cast<std::uint32_t>(b.winnerSource)
                  << " metric equality " << (a.metricValues==b.metricValues)
                  << " objective equality " << (a.objectiveScores==b.objectiveScores)
                  << " positions (" << p.x << ',' << p.y << ',' << p.z << ") and ("
                  << q.x << ',' << q.y << ',' << q.z << ')'
                  << " Stunts points " << a.bestState.stuntsScore.value_or(0u) << '/'
                  << b.bestState.stuntsScore.value_or(0u)
                  << " input counts " << a.bestInputs.size() << '/' << b.bestInputs.size();
        if (!sameInputs) {
            std::cerr << " first unequal index " << (input.first-a.bestInputs.begin()) << ':';
            writeInput(input.first,a.bestInputs.end());
            writeInput(input.second,b.bestInputs.end());
        }
        std::cerr << '\n';
        throw std::runtime_error("same-family certified Stunts states or input events disagree");
    }
}
// What an engine keeps apart from the points on a Stunts map: the attempt's number, and the car
// at the last accepted result. `engine` names the counterpart of the processor's.
void CheckPrograms(const SearchRequest &base, PhysicsBackend engine, const char *engineName) {
    constexpr std::uint64_t attempts = 16u;
    constexpr std::uint64_t firstAllowed = 6u;
    const auto both = [&](const char *condition, const char *name) {
        auto request = base;
        request.condition = CompileConditionScript(condition).program;
        Check(request.condition.has_value(),"compile a Stunts search condition");
        auto cpu = Search(request,PhysicsBackend::OptimizedCpu,1u,attempts,
                (std::string("CPU, ") + name).c_str());
        Equal(cpu,Search(request,engine,4u,attempts,
                (std::string(engineName) + ", " + name).c_str()));
        return cpu;
    };
    const auto numbered = both("iterations >= 6\ncar.points > 2","iterations");
    Check(numbered.winningIterationIndex && *numbered.winningIterationIndex + 1u >= firstAllowed,
          "an attempt before the sixth passed `iterations >= 6`");
    both("car.y >= last_improvement.y - 1000\ncar.points > 2","last improvement");
}
}  // namespace

int main(int argc,char **argv) {
    if (argc!=4) return 2;
    const std::string_view mode=argv[3];
    if (mode!="cpu" && mode!="cuda" && mode!="hip") return 2;
    diagnostics::UseLogFile(stderr);
    try {
        if (!release_search::kStuntExpressions) {
            SearchRequest held{"unused","unused"};
            held.evaluationTarget={kScriptedTargetEvaluationId,DefaultScriptedTargetOptionSettings()};
            held.evaluationTarget.settings["script"]="max car.points";
            bool refused = false;
            try { (void)EvaluateBaseline(held); }
            catch (const std::invalid_argument &error) {
                refused = std::string_view(error.what()) == release_search::kStuntNotice;
            }
            Check(refused,"Stunts search enabled by a held build");
            return 0;
        }
        const auto request = Base(argv[1],argv[2]);
        constexpr std::uint64_t attempts = 16u;
        const auto opt = Search(request,PhysicsBackend::OptimizedCpu,1u,attempts,"Optimized CPU");
        if (mode=="cpu") {
            Equal(opt,Search(request,PhysicsBackend::Reference,1u,attempts,"Reference"));
            Equal(opt,Search(request,PhysicsBackend::MultiThreadedCpu,2u,attempts,"Multi-threaded CPU"));
            CheckPrograms(request,PhysicsBackend::MultiThreadedCpu,"Multi-threaded CPU");
        } else {
            const auto backend = mode == "cuda" ? PhysicsBackend::Cuda : PhysicsBackend::Hip;
            Equal(opt,Search(request,backend,4u,attempts,argv[3]));
            CheckPrograms(request,backend,argv[3]);
        }
    } catch (const std::exception &error) {
        std::cerr << "Stunts native search witness: " << error.what() << '\n';
        return 1;
    }
}
