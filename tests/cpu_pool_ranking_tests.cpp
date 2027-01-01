// CPU threads sharing one search: a custom target's attempts are ranked in
// ID order (the same result as one thread's, published as it is found), and
// the run one thread found counts when the others found none.
#include "conditions/condition_program.h"
#include "evaluators/scripted_target_evaluator.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "searches/search_runner.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

using namespace forevertas;

namespace {

void Check(bool valid, const std::string &why) {
    if (!valid) throw std::runtime_error(why);
}

SearchRequest MakeRequest(const char *packs, const char *replay, const char *algorithm) {
    SearchRequest request{packs, replay};
    request.backend = PhysicsBackend::OptimizedCpu;
    request.validationSeed = 519033u;
    request.simulationHorizonMs = 1200u;
    const auto parsed = ParseInputScript("0.30 press up");
    Check(static_cast<bool>(parsed), "could not parse the base inputs");
    request.baseInputCommands = parsed.commands;
    request.searchAlgorithm = {algorithm, FindSearchAlgorithm(algorithm)->defaultSettings};
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    request.modifiers = {{kInputInsertionModifierId, FindModifier(kInputInsertionModifierId)->defaultSettings}};
    auto &pass = request.modifiers.front().settings;
    pass["minTimeMs"] = "0";
    pass["maxTimeMs"] = "290";
    pass["seed"] = "57";
    pass["steerEnabled"] = "false";
    pass["brakeEnabled"] = "false";
    pass["accelerateEnabled"] = "true";
    pass["accelerateMinCount"] = "0";   // (an attempt may change nothing)
    pass["accelerateMaxCount"] = "2";
    pass["accelerateMaxHoldMs"] = "290";
    request.evaluationTarget = {kScriptedTargetEvaluationId, DefaultScriptedTargetOptionSettings()};
    auto &target = request.evaluationTarget.settings;
    target["minTimeMs"] = "0";
    target["maxTimeMs"] = "1200";
    target["script"] = "max kmh(car.speed)";
    return request;
}

SearchRequest OnThreads(SearchRequest request, std::uint32_t threads) {
    request.backend = PhysicsBackend::MultiThreadedCpu;
    request.parallelSampleCount = threads;
    return request;
}

SearchRunControl Limited(std::uint64_t attempts, std::uint64_t firstId) {
    SearchRunControl control;
    control.iterationLimit = attempts;
    control.iterationIndexOffset = firstId;
    control.sampleBestTimeline = false;
    control.sampleImprovementTimelines = false;
    return control;
}

// Without a limit, until the best shown is as good as wanted: how long an
// improvement takes to be shown, whatever the threads do.
void MustShow(const SearchRequest &request, double wanted, std::uint64_t firstId, bool parkOne,
              const std::string &what) {
    SearchRunControl control = Limited(0u, firstId);
    control.iterationLimit.reset();
    std::atomic_bool shown{false};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    control.liveChanged = [&](const SearchLiveUpdate &live) {
        if (live.winnerSource != SearchWinnerSource::Mutation || live.bestScore < wanted) return;
        Check(live.winningIterationIndex && *live.winningIterationIndex >= firstId, what + ": ID outside its share");
        shown = true;
    };
    control.stopRequested = [&] { return shown || std::chrono::steady_clock::now() > deadline; };
    if (parkOne) {
        // (one thread gets no turn: another tab's search has its core)
        control.cpuTurn = [&](std::uint32_t worker, std::chrono::milliseconds) { return worker != 1u; };
    }
    const auto result = RunSearch(request, &control);
    Check(shown, what + ": the improvement was never shown");
    Check(result.bestScore >= wanted, what + ": the result lost the best shown");
}

void TestRanking(const char *packs, const char *replay) {
    constexpr std::uint64_t kAttempts = 60u, kOffset = std::uint64_t{1} << 40u;
    for (const std::uint64_t firstId : {std::uint64_t{0u}, kOffset}) {
        const auto request = MakeRequest(packs, replay, kBasicBruteForceSearchId);
        auto control = Limited(kAttempts, firstId);
        const auto one = RunSearch(request, &control);
        Check(one.winnerSource == SearchWinnerSource::Mutation, "the fixture never improves");
        std::cout << "basic from ID " << firstId << ": attempt " << *one.winningIterationIndex - firstId
                  << " reaches " << one.bestScore << std::endl;
        for (const std::uint32_t threads : {2u, 5u}) {
            const auto many = RunSearch(OnThreads(request, threads), &control);
            Check(many.iterations == kAttempts && many.winningIterationIndex == one.winningIterationIndex &&
                          many.bestScore == one.bestScore &&
                          std::equal(many.bestInputs.begin(), many.bestInputs.end(), one.bestInputs.begin(),
                                     one.bestInputs.end(), SameInputEvent),
                  std::to_string(threads) + " threads do not rank the attempts as one does");
        }
        MustShow(OnThreads(request, 3u), one.bestScore, firstId, false, "basic");
        MustShow(OnThreads(request, 3u), one.bestScore, firstId, true, "basic with a thread waiting");
        for (const char *const algorithm : {kTreeSearchId, kAdaptiveEscalationSearchId}) {
            const auto tree = OnThreads(MakeRequest(packs, replay, algorithm), 3u);
            const auto result = RunSearch(tree, &control);
            Check(result.iterations == kAttempts && result.winnerSource == SearchWinnerSource::Mutation &&
                          *result.winningIterationIndex >= firstId &&
                          *result.winningIterationIndex < firstId + kAttempts + 3u,
                  std::string(algorithm) + ": the winner's ID is not one of the search's");
            MustShow(tree, result.bestScore * 0.99, firstId, false, algorithm);
            MustShow(tree, result.bestScore * 0.99, firstId, true, std::string(algorithm) + " with a thread waiting");
        }
    }
}

// Each thread one attempt, of which only some meet the conditions.
void TestThreadsWithoutAResult(const char *packs, const char *replay) {
    constexpr std::uint64_t kAttempts = 12u;
    for (const char *const target : {kScriptedTargetEvaluationId, kVelocityEvaluationId}) {
        auto request = MakeRequest(packs, replay, kBasicBruteForceSearchId);
        if (target == std::string(kVelocityEvaluationId)) {
            request.evaluationTarget = {target, FindEvaluationTarget(target)->defaultSettings};
            request.evaluationTarget.settings["minTimeMs"] = "0";
            request.evaluationTarget.settings["maxTimeMs"] = "1200";
        }
        const auto condition = [&](const char *script) {
            auto compiled = CompileConditionScript(script);
            Check(compiled.program.has_value(), compiled.error.value_or("no condition"));
            request.condition = std::move(compiled.program);
        };
        condition("always 0.10-0.15: input.accelerate = 1");
        auto control = Limited(kAttempts, 0u);
        std::uint64_t meeting = 0u;
        for (std::uint64_t id = 0u; id < kAttempts; ++id) {
            auto alone = Limited(1u, id);
            try {
                RunSearch(request, &alone);
                ++meeting;
            } catch (const NoEligibleEvaluation &) {
            }
        }
        std::cout << target << ": " << meeting << " of " << kAttempts << " attempts meet the condition" << std::endl;
        Check(meeting != 0u && meeting != kAttempts, "the fixture does not separate the threads");
        const auto one = RunSearch(request, &control);
        const auto many = RunSearch(OnThreads(request, kAttempts), &control);
        Check(many.bestScore == one.bestScore && many.iterations == kAttempts &&
                      many.totalMutationCount == one.totalMutationCount && many.evaluatorCalls >= one.evaluatorCalls,
              std::string(target) + ": the threads without a result lost the one found");
        condition("car.speed < 0");
        bool none = false;
        try {
            RunSearch(OnThreads(request, kAttempts), &control);
        } catch (const NoEligibleEvaluation &error) {
            none = error.attemptWindow && error.attemptWindow->iterations == kAttempts;
        }
        Check(none, std::string(target) + ": a search without a result did not say so");
    }
}

}  // namespace

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    try {
        TestRanking(argv[1], argv[2]);
        TestThreadsWithoutAResult(argv[1], argv[2]);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
