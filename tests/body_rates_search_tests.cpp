#include "conditions/condition_program.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"
#include "test_part.h"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using forevertas::PhysicsBackend;
using forevertas::SearchResult;

SearchResult Run(const char *packs,const char *replay,PhysicsBackend backend,
                 const char *bodyScript=nullptr) {
    using namespace forevertas;
    SearchRequest request{packs,replay};
    const auto parsed=ParseInputScript(ExtractReplayInputScript(packs,replay));
    if (!parsed)throw std::runtime_error(*parsed.error);
    request.baseInputCommands=parsed.commands;
    request.backend=backend;
    request.parallelSampleCount=8u;
    request.simulationHorizonMs=6500u;
    request.searchAlgorithm.settings["autoPromoteBest"]="false";
    const auto *const modifier=FindModifier("random-steering");
    const auto *const evaluator=FindEvaluationTarget(kScriptedTargetEvaluationId);
    if (!modifier || !evaluator)throw std::runtime_error("parity fixture lacks its modifier or evaluator");
    request.modifiers={{modifier->id,modifier->defaultSettings}};
    auto &pass=request.modifiers.front().settings;
    pass["seed"]="8413";
    pass["minTimeMs"]=bodyScript?"0":"500";
    pass["maxTimeMs"]="5500";
    request.evaluationTarget={evaluator->id,evaluator->defaultSettings};
    auto &eval=request.evaluationTarget.settings;
    eval["minTimeMs"]="1000";
    eval["maxTimeMs"]="6000";
    // The device must read a genuinely different quantity, not alias the
    // old world XYZ angular velocity or silently replace it with zero.
    eval["script"]="max abs(car.velocity.localpitch-car.velocity.pitch) + "
                   "abs(car.velocity.localyaw-car.velocity.yaw) + abs(car.velocity.localroll-car.velocity.roll)\n"
                   "max abs(car.velocity.localpitch) + abs(car.velocity.localyaw) + abs(car.velocity.localroll)";
    const auto condition=CompileConditionScript(
            "car.prev.velocity.localpitch = car.prev.velocity.localpitch and "
            "car.prev.velocity.localyaw = car.prev.velocity.localyaw and "
            "car.prev.velocity.localroll = car.prev.velocity.localroll");
    const std::uint64_t attempts=bodyScript?64u:16u;
    if (bodyScript) {
        // One axis over a stretch where the car really turns about it.
        eval["script"]=bodyScript;
        eval["minTimeMs"]="1000";
        eval["maxTimeMs"]="3000";
        pass["maxTimeMs"]="3000";
        request.simulationHorizonMs=3100u;
        request.parallelSampleCount=IsGpuBackend(backend)?32u:2u;
    }
    if (!condition.program)throw std::runtime_error(condition.error.value_or("the body rates condition didn't compile"));
    request.condition=condition.program;
    SearchRunControl bound;
    bound.iterationLimit=attempts;
    bound.sampleBestTimeline=false;
    unsigned nativeBatches=0;
    if (backend==PhysicsBackend::Cuda || backend==PhysicsBackend::Hip) {
        const auto expected=backend==PhysicsBackend::Cuda ? forevervalidator::SimulationBackend::Cuda : forevervalidator::SimulationBackend::Hip;
        bound.deviceTurn=[&nativeBatches,expected](auto route,auto) {
            if (route!=expected) throw std::runtime_error("requested GPU was not used: SimulationBackend " +
                    std::to_string(static_cast<int>(route)) + ", not " + std::to_string(static_cast<int>(expected)) +
                    " (4 is CUDA, 6 HIP), after " + std::to_string(nativeBatches) + " turns");
            ++nativeBatches; return true;
        };
    }
    const auto result=RunSearch(request,&bound);
    if (bound.deviceTurn && nativeBatches<2) throw std::runtime_error("missing real baseline/batch device turns");
    if (result.iterations!=attempts || !std::isfinite(result.bestScore) ||
        result.objectiveScores.size()!=(bodyScript?1u:2u) ||
        !(result.objectiveScores.front()>0) || !(result.objectiveScores.back()>0))
        throw std::runtime_error("the body rates target did not score its bounded attempts with a nonzero objective");
    if ((result.deviceBatches!=0u)!=IsGpuBackend(backend)) throw std::runtime_error("the attempts did not run on the device asked for");
    std::cout << "deviceTurns=" << nativeBatches << " backend=" << PhysicsBackendId(backend)
              << " attempts=" << result.iterations << " objective=" << result.objectiveScores.front()
              << " score=" << result.bestScore << '\n';
    return result;
}

bool Same(const SearchResult &a,const SearchResult &b) {
    if (a.bestScore!=b.bestScore || a.objectiveScores!=b.objectiveScores ||
        a.bestEvaluationTimeMs!=b.bestEvaluationTimeMs || a.winnerSource!=b.winnerSource ||
        a.winningIterationIndex!=b.winningIterationIndex || a.bestInputs.size()!=b.bestInputs.size())return false;
    for (std::size_t i=0;i<a.bestInputs.size();++i)
        if (!forevertas::SameInputEvent(a.bestInputs[i],b.bestInputs[i]))return false;
    return true;
}

// Each axis and direction by itself, on another device than the Reference engine. (A rate that is missing, about the
// world's axes, or of the wrong sign gives another result.)
// (check 0 of the test is the two of them together; these are the next)
void CompareBodyRates(const char *packs,const char *replay,PhysicsBackend backend,
                      const forevertas::tests::TestPart &part) {
    std::size_t check=1;
    for (const char *script : {"max car.velocity.localpitch","max 0 - car.velocity.localpitch",
                               "max car.velocity.localyaw","max 0 - car.velocity.localyaw",
                               "max car.velocity.localroll","max 0 - car.velocity.localroll"}) {
        if (!part.Has(check++)) continue;
        const auto result=Run(packs,replay,backend,script);
        std::cout << "  " << script << ": " << result.bestScore << '\n';
        if (!(result.bestScore>=0.1)) throw std::runtime_error(std::string(script)+": the car hardly turns, use another replay");
        if (!Same(Run(packs,replay,PhysicsBackend::Reference,script),result))
            throw std::runtime_error(std::string(script)+": another result than the Reference engine's");
    }
}
}

int main(int argc,char **argv) {
    if (argc!=4 && argc!=5)return 2;
    const auto part=argc==5 ? forevertas::tests::ParsePart(argv[4]) : forevertas::tests::TestPart{};
    if (!part)return 2;
    const std::string_view mode=argv[1];
    if (mode!="body-ref" && mode!="body-cpu" && mode!="body-cuda" && mode!="body-hip")return 2;
    try {
        const bool onDevice=mode=="body-cuda" || mode=="body-hip";
        const auto backend=mode=="body-cuda" ? PhysicsBackend::Cuda
                : mode=="body-hip" ? PhysicsBackend::Hip : PhysicsBackend::MultiThreadedCpu;
        if (part->Has(0)) {
            const auto ref=Run(argv[2],argv[3],PhysicsBackend::Reference);
            const auto opt=Run(argv[2],argv[3],PhysicsBackend::OptimizedCpu);
            if (!Same(ref,opt)) throw std::runtime_error("body: Reference and Optimized outputs differ");
            if (mode!="body-ref" && !Same(ref,Run(argv[2],argv[3],backend)))
                throw std::runtime_error(onDevice ? "body: device and Reference outputs differ"
                                                  : "body: MT and Reference outputs differ");
        }
        if (mode!="body-ref") CompareBodyRates(argv[2],argv[3],backend,*part);
        return 0;
    } catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
