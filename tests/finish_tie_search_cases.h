#ifndef FOREVERTAS_TESTS_FINISH_TIE_SEARCH_CASES_H
#define FOREVERTAS_TESTS_FINISH_TIE_SEARCH_CASES_H

// Finishes at the same time, with fewer inputs each: taps after the finish are
// taken out again, which changes no finish time. Every engine has to take the
// same attempts for better ones as the CPU, whatever the size of the batches.

#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>

namespace forevertas_tests {

inline bool CheckFinishTieSearches(const char *packs, const char *replay, forevertas::PhysicsBackend gpu) {
    using namespace forevertas;
    const auto *const steering = FindModifier(kRandomSteeringModifierId);
    const auto *const deletion = FindModifier(kInputDeletionModifierId);
    const auto *const finish = FindEvaluationTarget(kPreciseFinishTimeEvaluationId);
    if (steering == nullptr || deletion == nullptr || finish == nullptr) throw std::runtime_error("missing finish tie search options");
    const std::string script = ExtractReplayInputScript(packs, replay);
    const auto run = [&](const InputScriptParseResult &base, PhysicsBackend on, std::uint32_t batch, std::uint64_t attempts, const OptionConfiguration &modifier) {
        if (!base) throw std::runtime_error(*base.error);
        SearchRequest request{packs, replay};
        request.baseInputCommands = base.commands;
        request.simulationHorizonMs = 30000u;
        request.modifiers = {modifier};
        request.evaluationTarget = {finish->id, finish->defaultSettings};
        request.backend = on;
        request.parallelSampleCount = batch;
        // (from one base throughout: a search that goes on from each new best finds other ones with batches of another size)
        request.searchAlgorithm.settings["autoPromoteBest"] = "false";
        SearchRunControl control;
        control.iterationLimit = attempts;
        control.reuseLoadedSandbox = true;
        return RunSearch(request, &control);
    };
    const SearchResult plain = run(ParseInputScript(script), PhysicsBackend::OptimizedCpu, 1u, 1u, {steering->id, steering->defaultSettings});
    if (!plain.bestState.raceCompleted) {
        std::cerr << "finish ties: the replay does not finish within 30 s\n";
        return false;
    }
    const std::int64_t finishMs = static_cast<std::int64_t>(plain.bestState.timeMs) / 10 * 10;
    std::string taps = script;
    for (int n = 0; n < 4; ++n) {
        const std::string side = n % 2 == 0 ? "left" : "right";
        const auto at = [&](std::int64_t ms) {
            const std::string hundredths = std::to_string((finishMs + ms) / 10 % 100);
            return std::to_string((finishMs + ms) / 1000) + (hundredths.size() == 1u ? ".0" : ".") + hundredths;
        };
        taps += "\n" + at(100 + 100 * n) + " press " + side + "\n" + at(150 + 100 * n) + " rel " + side;
    }
    OptionConfiguration removed{deletion->id, deletion->defaultSettings};
    removed.settings["minTimeMs"] = std::to_string(finishMs - 100);
    removed.settings["maxTimeMs"] = std::to_string(finishMs + 1000);
    const InputScriptParseResult base = ParseInputScript(taps + "\n");
    const SearchResult cpu = run(base, PhysicsBackend::OptimizedCpu, 1u, 64u, removed);
    bool okay = cpu.mutationImprovementCount != 0u;
    if (!okay) std::cerr << "finish ties: no attempt was better\n";
    for (const std::uint32_t batch : {64u, 16u, 5u}) {
        const SearchResult its = run(base, gpu, batch, 64u, removed);
        const bool same = cpu.winningIterationIndex == its.winningIterationIndex &&
                cpu.mutationImprovementCount == its.mutationImprovementCount;
        std::cout << "finish ties, batches of " << batch << ": " << (same ? "same" : "DIFFERENT") << ", improvements "
                  << cpu.mutationImprovementCount << '/' << its.mutationImprovementCount << std::endl;
        okay &= same;
    }
    return okay;
}

}  // namespace forevertas_tests

#endif
