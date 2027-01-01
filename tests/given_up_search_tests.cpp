// Searches on a map whose script gives up when the car stands still for too long:
// an attempt ends there, without a score for that tick or a later one, and
// keeps what it scored before.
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

constexpr std::int64_t kBaseGivesUpMs = 15640;
constexpr std::int64_t kHorizonMs = 18000;

void Check(bool okay, const std::string &why) {
    if (!okay) throw std::runtime_error(why);
}

struct Window {
    std::int64_t changeFromMs, changeToMs, scoreFromMs, scoreToMs;
};

// The later a tick, the better: what comes after giving up would win.
SearchResult Run(const char *packs, const char *replay, PhysicsBackend backend, std::uint32_t parallel,
                 const char *algorithmId, const Window &window, const std::string &conditions, bool recordedInputs = false) {
    SearchRequest request{packs, replay};
    request.backend = backend;
    request.parallelSampleCount = parallel;
    request.simulationHorizonMs = static_cast<std::uint32_t>(kHorizonMs);
    if (!recordedInputs) request.baseInputCommands = ParseInputScript("0.00 press up").commands;
    const auto *const algorithm = FindSearchAlgorithm(algorithmId);
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    const auto *const target = FindEvaluationTarget(kScriptedTargetEvaluationId);
    Check(algorithm && insertion && target, "missing search parts");
    request.searchAlgorithm = {algorithm->id, algorithm->defaultSettings};
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    request.modifiers = {{insertion->id, insertion->defaultSettings}};
    auto &pass = request.modifiers.front().settings;
    pass["seed"] = "8413";
    pass["minTimeMs"] = std::to_string(window.changeFromMs);
    pass["maxTimeMs"] = std::to_string(window.changeToMs);
    pass["accelerateEnabled"] = "false";
    pass["steerEnabled"] = pass["brakeEnabled"] = "true";
    request.evaluationTarget = {target->id, target->defaultSettings};
    request.evaluationTarget.settings["minTimeMs"] = std::to_string(window.scoreFromMs);
    request.evaluationTarget.settings["maxTimeMs"] = std::to_string(window.scoreToMs);
    request.evaluationTarget.settings["script"] = "max race.time";
    if (!conditions.empty()) {
        const auto compiled = CompileConditionScript(conditions);
        Check(compiled.program.has_value(), compiled.error.value_or("no conditions"));
        request.condition = compiled.program;
    }
    SearchRunControl control;
    control.iterationLimit = 24u;
    control.sampleBestTimeline = true;
    control.sampleImprovementTimelines = false;
    return RunSearch(request, &control);
}

// The best's own run ends at the tick that gave up, one after the best's last
// score, or goes on to the horizon.
void CheckBest(const SearchResult &result, const Window &window) {
    Check(!result.bestTimeline.empty(), "the best has no run");
    const std::int64_t endMs = result.bestTimeline.back().timeMs;
    std::cout << "  scored at " << result.bestEvaluationTimeMs << ", its run ends at " << endMs << '\n';
    const std::int64_t lastMs = endMs < kHorizonMs ? std::min(endMs - 10, window.scoreToMs) : window.scoreToMs;
    Check(result.bestEvaluationTimeMs == static_cast<double>(lastMs), "the best is not the last tick that counts");
    Check(lastMs >= kBaseGivesUpMs - 10, "the best is worse than the base");
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 4) {
        std::cerr << "usage: forevertas-given-up-search-tests (reference|multi|tree) PACKS REPLAY\n";
        return 2;
    }
    const std::string mode = argv[1];
    const PhysicsBackend backend = mode == "reference" ? PhysicsBackend::Reference
            : mode == "multi" ? PhysicsBackend::MultiThreadedCpu : PhysicsBackend::OptimizedCpu;
    const char *const algorithm = mode == "tree" ? kTreeSearchId : kBasicBruteForceSearchId;
    int failures = 0;
    const auto test = [&](const char *name, const auto &body) {
        std::cout << mode << ' ' << name << std::endl;
        try {
            body();
        } catch (const std::exception &error) {
            std::cout << "  FAILED: " << error.what() << '\n';
            ++failures;
        }
    };
    const Window across{12000, 14000, 14000, 17000};
    const std::string rule = "always 14.50-15.50: car.speed < 5000";
    test("across", [&] { CheckBest(Run(argv[2], argv[3], backend, 2u, algorithm, across, ""), across); });
    test("with a rule", [&] { CheckBest(Run(argv[2], argv[3], backend, 2u, algorithm, across, rule), across); });
    // (changes this late do not get the car going again)
    const Window after{15500, 15600, 15700, 17000};
    test("only afterwards", [&] {
        std::string said;
        try {
            Run(argv[2], argv[3], backend, 2u, algorithm, after, "");
        } catch (const std::exception &error) {
            said = error.what();
        }
        std::cout << "  " << said << '\n';
        Check(said.find("no iteration satisfied the selected evaluation target") != std::string::npos, "a tick after giving up scored");
    });
    // (with the recorded inputs the car drives on: the same ticks count)
    test("only afterwards, not given up", [&] {
        const auto result = Run(argv[2], argv[3], backend, 2u, algorithm, after, "", true);
        std::cout << "  scored at " << result.bestEvaluationTimeMs << '\n';
        Check(result.bestEvaluationTimeMs == static_cast<double>(after.scoreToMs), "the last tick did not score");
    });
    test("base over before the changes", [&] {
        std::string said;
        try {
            Run(argv[2], argv[3], backend, 2u, algorithm, {16000, 16500, 16500, 17000}, "");
        } catch (const std::exception &error) {
            said = error.what();
        }
        std::cout << "  " << said << '\n';
        Check(said.find("a script of the map ends the base run") != std::string::npos, "the user is not told");
    });
    return failures == 0 ? 0 : 1;
}
