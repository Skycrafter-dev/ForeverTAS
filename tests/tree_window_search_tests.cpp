#include "conditions/condition_program.h"
#include "mutations/replay_input_script.h"
#include "mutations/input_event_utils.h"
#include "replay_file_io.h"
#include "physics_backend.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"

#include <algorithm>
#include <cstdint>
#include <atomic>
#include <chrono>
#include <map>
#include <thread>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace forevertas;

void Check(bool okay, const char *why) {
    if (!okay) throw std::runtime_error(why);
}

struct Traces {
    bool baseline = false;
    std::uint64_t qualified = 0u;
    std::uint64_t rejected = 0u;
    std::vector<std::int32_t> qualifiedBrakeTimes;
};

SearchResult Run(const char *packs, const char *replay, const char *rule, Traces &traces,
                 bool varied = false, bool adaptive = false) {
    SearchRequest request{packs, replay};
    request.backend = PhysicsBackend::OptimizedCpu;
    request.parallelSampleCount = 1u;
    request.simulationHorizonMs = 1400u;
    request.baseInputCommands = ParseInputScript("0.00 press up").commands;
    const auto *const algorithm = FindSearchAlgorithm(adaptive ? kAdaptiveEscalationSearchId : kTreeSearchId);
    const auto *const modifier = FindModifier(kInputInsertionModifierId);
    const auto *const target = FindEvaluationTarget(kScriptedTargetEvaluationId);
    Check(algorithm && modifier && target, "missing Tree window test algorithms");
    request.searchAlgorithm = {algorithm->id, algorithm->defaultSettings};
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    request.searchAlgorithm.settings["segmentCount"] = "4";
    if (auto leafCount = request.searchAlgorithm.settings.find("leafCount");
        leafCount != request.searchAlgorithm.settings.end())
        leafCount->second = "4";
    request.modifiers = {{modifier->id, modifier->defaultSettings}};
    auto &pass = request.modifiers.front().settings;
    pass["seed"] = "8413";
    pass["minTimeMs"] = "1200";
    pass["maxTimeMs"] = varied ? "1260" : "1200";
    pass["steerEnabled"] = "false";
    pass["brakeEnabled"] = "true";
    pass["brakeMinCount"] = pass["brakeMaxCount"] = "1";
    pass["brakeMaxHoldMs"] = "0";
    request.evaluationTarget = {target->id, target->defaultSettings};
    auto &evaluation = request.evaluationTarget.settings;
    evaluation["minTimeMs"] = evaluation["maxTimeMs"] = varied ? "1300" : "800";
    evaluation["script"] = "max car.speed";

    const auto compiled = CompileConditionScript(rule);
    Check(compiled.program.has_value(), "bad window test rule");
    request.condition = compiled.program;
    SearchRunControl bound;
    bound.iterationLimit = varied ? 24u : 3u;
    bound.sampleBestTimeline = false;
    bound.sampleImprovementTimelines = false;
    bound.attemptCompleted = [&](std::optional<std::uint64_t> attempt,
                                 std::optional<SearchLiveUpdate> sample) {
        if (!attempt) {
            traces.baseline = sample.has_value();
        } else if (sample) {
            ++traces.qualified;
            for (const auto &event : sample->bestInputs) {
                if (event.action == SandboxInputAction::Brake)
                    traces.qualifiedBrakeTimes.push_back(event.timeMs);
            }
        } else {
            ++traces.rejected;
        }
    };
    return RunSearch(request, &bound);
}
// Native fixture for time/iteration-bearing pass windows. This goes through
// the production search request, algorithm registry and actual A12 physics.
struct Receipt {
    bool seedPublished = false;
    bool seedQualified = false;
    std::optional<double> seedNativeSpeedSquared;
    std::map<std::uint64_t, std::optional<SearchLiveUpdate>> attempts;
};
struct ContextCase {
    const char *name;
    const char *rule;
    bool base;
    unsigned mask; // bits 0..3 are the first through fourth mutation
    enum Wait { None, Restart, Improvement } wait = None;
};
const ContextCase kCases[] = {
    {"static-true", "always 0.20-0.22: input.accelerate = 1", true, 15},
    {"prefix-ordinal", "once 0.20-0.22: iterations = 2", false, 2},
    {"early-always", "always 0.20-0.22: iterations >= 3", false, 12},
    {"late-once", "once 1.20-1.23: iterations = 2 and input.brake = 1", false, 2},
    {"late-always", "always 1.20-1.23: iterations != 2 or input.brake = 0", true, 13},
    {"offset-leaf", "once 0.20-0.22: iterations = 19", false, 2},
    {"restart-clock", "once 0.20-0.22: iterations = 0 or time_since(last_restart.time) >= 0.75", true, 14, ContextCase::Restart},
    {"improvement-clock", "always 0.20-0.22: iterations <= 1 or time_since(last_improvement.time) < 0.75", true, 3, ContextCase::Improvement}
};

SearchRequest Fixture(const char *packs, const char *replay, const char *algorithmId,
                      const ContextCase &row, PhysicsBackend backend) {
    SearchRequest r{packs,replay};
    const auto parsed = ParseInputScript(ExtractReplayInputScript(packs,replay));
    Check(bool(parsed) && !parsed.commands.empty(), "A12 input data missing");
    r.baseInputCommands = parsed.commands;
    r.backend = backend;
    r.parallelSampleCount = (backend==PhysicsBackend::Cuda || backend==PhysicsBackend::Hip) ? 4 : 1;
    r.calibrateCudaParallelSampleCount = false;
    r.simulationHorizonMs = 1400u;
    const auto *a = FindSearchAlgorithm(algorithmId);
    const auto *m = FindModifier(kInputInsertionModifierId);
    const auto *e = FindEvaluationTarget(kScriptedTargetEvaluationId);
    Check(a && m && e, "missing native algorithms");
    r.searchAlgorithm = {a->id,a->defaultSettings};
    auto &alg = r.searchAlgorithm.settings;
    for (const auto &kv : std::map<std::string,std::string>{{"autoPromoteBest","false"},{"segmentCount","4"},{"leafCount","4"}})
        if (alg.count(kv.first)) alg[kv.first] = kv.second;
    r.modifiers = {{m->id,m->defaultSettings}};
    auto &p = r.modifiers.front().settings;
    p["seed"]="8413";
    const bool late=std::string(row.name).rfind("late-",0)==0;
    p["minTimeMs"]=p["maxTimeMs"]=late ? "1200" : "600";
    p["steerEnabled"]="false"; p["brakeEnabled"]="true";
    p["brakeMinCount"]=p["brakeMaxCount"]="1"; p["brakeMaxHoldMs"]="0";
    r.evaluationTarget = {e->id,e->defaultSettings};
    auto &eval = r.evaluationTarget.settings;
    eval["minTimeMs"]=eval["maxTimeMs"]="800";
    eval["script"]=row.wait == ContextCase::Improvement ? "min car.speed" : "max car.speed";
    const auto c=CompileConditionScript(row.rule);
    if (!c.program) throw std::runtime_error(std::string(row.name)+": "+c.error.value_or("compile error"));
    r.condition=c.program;
    return r;
}

Receipt Observe(const SearchRequest &r, const ContextCase &row) {
    const std::string label=std::string(row.name)+"/"+r.searchAlgorithm.id;
    SearchRunControl bound;
    bound.iterationLimit=4u;
    bound.iterationIndexOffset=(std::string(row.name)=="offset-leaf" ? 17u : 0u);
    bound.sampleBestTimeline=false;
    bound.sampleImprovementTimelines=false;
    Receipt receipt;
    const auto speedSquared=[](const SearchLiveUpdate &sample) {
        const auto &v=sample.bestState.car.linearSpeed;
        return double(v.x)*v.x+double(v.y)*v.y+double(v.z)*v.z;
    };
    bound.attemptCompleted=[&](auto ordinal, std::optional<SearchLiveUpdate> sample) {
        if (!ordinal) {
            Check(!receipt.seedPublished,"baseline emitted twice");
            receipt.seedPublished=true; receipt.seedQualified=sample.has_value();
            if(sample) receipt.seedNativeSpeedSquared=speedSquared(*sample);
        } else {
            if (!receipt.attempts.emplace(*ordinal,sample).second) throw std::runtime_error(label+": duplicate ordinal");
        }
        // Real wall-clock separation, not a forged condition context or elapsed
        // race time. Delay between complete attempts only, never on a physics tick.
        if ((row.wait==ContextCase::Restart && ordinal && *ordinal==0) ||
            (row.wait==ContextCase::Improvement && (!ordinal || *ordinal==1)))
            std::this_thread::sleep_for(std::chrono::milliseconds(950));
    };
    const auto result=RunSearch(r,&bound);
    if (result.iterations!=4 || receipt.seedQualified!=row.base || !receipt.seedPublished || receipt.attempts.size()!=4)
        throw std::runtime_error(label+": missing base or attempts");
    for (unsigned i=0;i<4;++i) {
        const auto id=bound.iterationIndexOffset+i;
        const auto &sample=receipt.attempts.at(id);
        if (bool(sample)!=bool(row.mask&(1u<<i))) throw std::runtime_error(label+": qualification differs for ordinal "+std::to_string(id));
        if (sample && (sample->winningIterationIndex!=id || sample->bestState.timeMs!=800u ||
                      sample->bestEvaluationTimeMs!=800.0 || sample->bestInputs.empty()))
            throw std::runtime_error(label+": accepted result lost its true score state/input trace");
    }
    if (row.wait==ContextCase::Improvement) {
        // Waiting after the seed made it older than the threshold. Only a
        // physical score improvement can reset the timestamp for ordinal 1.
        const auto &improved=receipt.attempts.at(0);
        if (!improved || !receipt.seedNativeSpeedSquared || result.winningIterationIndex!=0u ||
            !(speedSquared(*improved)<*receipt.seedNativeSpeedSquared))
            throw std::runtime_error(label+": no genuine first brake-induced speed improvement");
    }
    const auto &snap=result.bestSnapshot.View();
    Check(result.bestEvaluationTimeMs==800. && result.bestState.timeMs==800u && snap.timeMs==800u &&
          result.bestState.car.position.x==snap.car.position.x && result.bestState.car.position.z==snap.car.position.z,
          "later qualification replaced the real earlier score/snapshot");
    return receipt;
}

void CheckSame(const Receipt &a,const Receipt &b) {
    if (a.seedQualified!=b.seedQualified || a.attempts.size()!=b.attempts.size()) throw std::runtime_error("Basic parity: row count");
    for (const auto &[id,x]:a.attempts) {
        const auto &y=b.attempts.at(id);
        if (bool(x)!=bool(y)) throw std::runtime_error("Basic parity: qualification");
        if (!x) continue;
        if (x->bestScore!=y->bestScore || x->bestEvaluationTimeMs!=y->bestEvaluationTimeMs ||
            x->bestState.car.position.x!=y->bestState.car.position.x || x->bestState.car.position.z!=y->bestState.car.position.z ||
            x->objectiveScores!=y->objectiveScores || x->metricValues!=y->metricValues ||
            x->bestInputs.size()!=y->bestInputs.size() || !std::equal(x->bestInputs.begin(),x->bestInputs.end(),y->bestInputs.begin(),SameInputEvent))
            throw std::runtime_error("Basic parity: deterministic candidate, scored pose or objective differs for ordinal "+std::to_string(id));
    }
}

void CpuMatrix(const char *packs,const char *replay) {
    for (const auto &row:kCases) {
        const auto run=[&](const char *id){return Observe(Fixture(packs,replay,id,row,PhysicsBackend::OptimizedCpu),row);};
        const auto basic=run(kBasicBruteForceSearchId);
        for (const auto *id:{kTreeSearchId,kAdaptiveEscalationSearchId}) {
            const auto sibling=run(id);
            CheckSame(basic,sibling);
        }
        std::cout << row.name << ": base=" << row.base << " mask=" << row.mask << ", Basic/Tree/Adaptive exact\n";
    }
}

void DeviceRoute(const char *packs,const char *replay,PhysicsBackend backend) {
    // One 4-attempt search only. Never open a GPU in default CPU tests.
    const auto &row=kCases[1]; // base fails, mutation ordinal 1 alone qualifies in the shared prefix
    auto r=Fixture(packs,replay,kTreeSearchId,row,backend);
    SearchRunControl bound; bound.iterationLimit=4; bound.sampleBestTimeline=false; bound.sampleImprovementTimelines=false;
    std::atomic_uint deviceTurns{0u};
    {
        const auto expected=backend==PhysicsBackend::Hip ? forevervalidator::SimulationBackend::Hip
                                                        : forevervalidator::SimulationBackend::Cuda;
        bound.deviceTurn=[&,expected](forevervalidator::SimulationBackend actual, std::chrono::milliseconds) {
            if (actual!=expected) throw std::runtime_error("device Tree ran on a different native backend");
            deviceTurns.fetch_add(1u,std::memory_order_relaxed);
            return true;
        };
    }
    const auto res=RunSearch(r,&bound);
    if (deviceTurns.load(std::memory_order_relaxed)<2u)
        throw std::runtime_error("no native GPU baseline and candidate batch observed; CPU fallback is not a pass");
    Check(res.iterations==4 && res.winnerSource==SearchWinnerSource::Mutation && res.winningIterationIndex==1u &&
          res.bestEvaluationTimeMs==800. && res.bestState.timeMs==800u && !res.bestInputs.empty(),
          "device Tree segmented Basic rejected or scored the wrong attempt");
    std::cout<<(backend==PhysicsBackend::Hip?"HIP":"CUDA")<<": bounded segmented Tree 4 attempts, winning ordinal 1, score and state 800 ms";
    std::cout << ", native device turns " << deviceTurns.load(std::memory_order_relaxed);
    std::cout << '\n';
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 3 && argc != 4) return 2;
    try {
        if (argc==4) {
            const std::string mode(argv[3]);
            if (mode=="--cpu-context") CpuMatrix(argv[1],argv[2]);
            else if (mode=="--cuda") DeviceRoute(argv[1],argv[2],PhysicsBackend::Cuda);
            else if (mode=="--hip") DeviceRoute(argv[1],argv[2],PhysicsBackend::Hip);
            else return 2;
            return 0;
        }
        Traces always;
        const auto bestBase = Run(argv[1], argv[2], "always 1.20-1.23: input.brake = 0", always);
        Check(always.baseline && always.rejected == 3u && always.qualified == 0u &&
              bestBase.winnerSource == forevertas::SearchWinnerSource::Baseline && bestBase.iterations == 3u,
              "an early score survived a failed later Always window");

        for (const bool adaptive : {false, true}) {
            Traces once;
            const auto best = Run(argv[1], argv[2], "once 1.20-1.23: input.brake = 1", once, false, adaptive);
            Check(!once.baseline && once.qualified == 3u && once.rejected == 0u &&
                  best.winnerSource == forevertas::SearchWinnerSource::Mutation && best.bestEvaluationTimeMs == 800.0,
                  "a late Once event did not qualify the earlier score");
            Check(!once.qualifiedBrakeTimes.empty() && best.bestState.timeMs == 800u,
                  "qualified result lost its input trace or matching score state");
        }

        Traces varied;
        const auto siblings = Run(argv[1], argv[2],
                                  "once 0.20-0.21: input.accelerate = 1\nalways 1.20-1.22: input.brake = 0",
                                  varied, true);
        Check(varied.baseline && varied.qualified > 0u && varied.rejected > 0u &&
              varied.qualified + varied.rejected == 24u && siblings.iterations == 24u,
              "a Tree sibling leaked a failed Always or lost a shared fulfilled Once");
        Check(std::all_of(varied.qualifiedBrakeTimes.begin(), varied.qualifiedBrakeTimes.end(),
                          [](std::int32_t ms) { return ms > 1220; }),
              "a brake inside the forbidden window reached the qualified results");

        Traces immutable;
        bool refused = false;
        try {
            static_cast<void>(Run(argv[1], argv[2], "once 0.10-0.20: input.brake = 1", immutable, true));
        } catch (const std::invalid_argument &error) {
            refused = std::string(error.what()).find("unchanged prefix") != std::string::npos;
        }
        Check(refused && immutable.qualified == 0u && immutable.rejected == 0u,
              "an unsatisfiable Once in the immutable prefix did not get a preflight explanation");
        Traces movingClock;
        const auto all=Run(argv[1],argv[2],"always 1.20-1.23: iterations >= 0",movingClock);
        Check(all.iterations==3u && movingClock.baseline && movingClock.qualified==3u,
              "an Always condition true for every attempt was not preserved");
        std::cout << "CPU Tree/Adaptive windows: late Always rejection, late Once qualification, "
                     "snapshot timing, cloned sibling isolation and immutable-prefix refusal\n";
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
