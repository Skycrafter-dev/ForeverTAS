#include "conditions/condition_program.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "searches/search_runner.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace forevertas;

// Test exact local backends, including the native worker fan-out path. In the
// two-worker case indices 0,2 and 1,3 go to separate workers. One worker has
// no eligible result at all; this must not cancel the successful worker.
void Run(const char *packs, const char *replay, PhysicsBackend backend,
         const char *algorithm, const char *name, const char *rule, int expectedWinner) {
    SearchRequest request{packs, replay};
    const auto base = ParseInputScript(ExtractReplayInputScript(packs, replay));
    if (!base || base.commands.empty()) throw std::runtime_error("missing actual A12 input commands");
    request.baseInputCommands = base.commands;
    request.backend = backend;
    const bool pool = backend == PhysicsBackend::MultiThreadedCpu;
    request.parallelSampleCount = pool ? 2u : 1u;
    request.simulationHorizonMs = 1400u;
    const auto *a = FindSearchAlgorithm(algorithm);
    const auto *m = FindModifier(kInputInsertionModifierId);
    const auto *t = FindEvaluationTarget(kScriptedTargetEvaluationId);
    if (!a || !m || !t) throw std::runtime_error("missing native search components");
    request.searchAlgorithm = {a->id, a->defaultSettings};
    auto &algorithmSettings = request.searchAlgorithm.settings;
    for (const auto &s : {std::pair{"autoPromoteBest","false"}, {"segmentCount","4"},
                           {"leafCount","4"}, {"flatWorkerCount","0"}})
        if (algorithmSettings.count(s.first)) algorithmSettings[s.first]=s.second;
    request.modifiers = {{m->id,m->defaultSettings}};
    auto &pass = request.modifiers.front().settings;
    pass["seed"]="8413";
    pass["minTimeMs"]=pass["maxTimeMs"]="600";
    pass["steerEnabled"]="false"; pass["brakeEnabled"]="true";
    pass["brakeMinCount"]=pass["brakeMaxCount"]="1"; pass["brakeMaxHoldMs"]="0";
    request.evaluationTarget = {t->id,t->defaultSettings};
    auto &score = request.evaluationTarget.settings;
    score["minTimeMs"]=score["maxTimeMs"]="800"; score["script"]="max car.speed";
    const auto condition=CompileConditionScript(rule);
    if (!condition.program) throw std::runtime_error(condition.error.value_or("invalid condition"));
    request.condition=condition.program;
    SearchRunControl bound;
    bound.iterationLimit=4u; bound.sampleBestTimeline=false; bound.sampleImprovementTimelines=false;
    std::atomic_uint workers{0};
    bound.cpuTurn=[&](std::uint32_t lane, std::chrono::milliseconds) {
        if (lane < 8u) workers.fetch_or(1u<<lane,std::memory_order_relaxed);
        return true;
    };
    const auto label=std::string(PhysicsBackendId(backend))+"/"+algorithm+"/"+name;
    try {
        const auto result=RunSearch(request,&bound);
        if (expectedWinner < 0 || result.iterations != 4u ||
            result.winnerSource != SearchWinnerSource::Mutation ||
            result.winningIterationIndex!=static_cast<std::uint64_t>(expectedWinner) ||
            result.bestEvaluationTimeMs!=800.0 || result.bestState.timeMs!=800u ||
            result.bestSnapshot.View().timeMs!=800u || result.bestInputs.empty())
            throw std::runtime_error("wrong qualified candidate, total work or scoring frame");
        std::cout << label << ": four attempts; winner " << *result.winningIterationIndex << ", score 800 ms";
    } catch (const NoEligibleEvaluation &) {
        if (expectedWinner>=0) throw std::runtime_error(label+": no-score shard discarded the qualifying candidate");
        std::cout << label << ": correctly no eligible result";
    }
    const auto mask=workers.load(std::memory_order_relaxed);
    if (pool && mask != 3u) throw std::runtime_error(label+": did not observe both native worker IDs via CPU admission");
    std::cout << ", worker mask " << mask << '\n';
}
} // namespace

int main(int argc, char **argv) {
    if(argc!=4) return 2;
    const auto backend=forevertas::ParsePhysicsBackend(argv[3]);
    if(!backend || (*backend!=forevertas::PhysicsBackend::Reference && *backend!=forevertas::PhysicsBackend::OptimizedCpu &&
                    *backend!=forevertas::PhysicsBackend::MultiThreadedCpu)) return 2;
    try {
        for(const auto *algorithm : {forevertas::kBasicBruteForceSearchId,forevertas::kTreeSearchId,forevertas::kAdaptiveEscalationSearchId}) {
            Run(argv[1],argv[2],*backend,algorithm,"once","once 0.20-0.22: iterations = 2",1);
            Run(argv[1],argv[2],*backend,algorithm,"always","always 0.20-0.22: iterations = 3",2);
            Run(argv[1],argv[2],*backend,algorithm,"empty","once 0.20-0.22: iterations = 8",-1);
        }
    } catch(const std::exception &error) { std::cerr<<error.what()<<'\n'; return 1; }
}
