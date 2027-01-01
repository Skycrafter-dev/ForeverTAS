// How fast searches go with and without the functions that read the latest
// ticks (ticks_at_least, ticks_ago, sum_ticks, max_ticks), on one engine: run
// it from two builds in turn to compare them. By hand; no test.
//
// Every line: the case, the attempts, attempts a second of processor time,
// attempts a second of real time, and the best's score and attempt (the same
// in both builds, or they did not do the same work). The time a search takes
// before its first attempts is taken off: each case runs with few and with all
// of its attempts, after a run with few that does not count.
#include "conditions/condition_program.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"

#include <chrono>
#include <cstdint>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace forevertas;

struct Case {
    const char *name;
    int horizonMs, changeFromMs, changeToMs, scoreFromMs, scoreToMs;
    std::string target;       // a Custom target's script; empty: the Velocity target
    std::string conditions;
};

const std::string kPlainTarget = "max car.speed + 0.1 * car.y - abs(car.velocity.localyaw)\nmin abs(input.steer)";
const std::string kRule = "car.speed > 1 and (car.wheels.backleft.groundcontact = 1 or car.y > 2)";

std::vector<Case> Cases() {
    return {
            // no look-back function
            {"short-velocity", 2000, 1000, 1900, 1800, 2000, "", ""},
            {"short-custom", 2000, 1000, 1900, 1500, 2000, kPlainTarget, ""},
            {"short-conditions", 2000, 1000, 1900, 1000, 2000, "", kRule},
            {"long-velocity", 8000, 1000, 7500, 7500, 8000, "", ""},
            {"long-custom-conditions", 8000, 1000, 7500, 1000, 8000, kPlainTarget, kRule},
            {"long-windows", 8000, 1000, 7500, 6000, 8000, kPlainTarget, kRule + "\nalways 1-7: car.speed < 1000\nonce 2-6: car.speed > 1"},
            // the same with some
            {"look-back-1", 8000, 1000, 7500, 1000, 8000, kPlainTarget, kRule + "\nticks_ago(10, car.speed) < 1000"},
            {"look-back-8", 8000, 1000, 7500, 1000, 8000,
             "max car.speed + 0.1 * car.y - abs(car.velocity.localyaw) + sum_ticks(8, car.speed) - 8 * ticks_ago(7, car.speed) + "
             "max_ticks(32, car.speed) + ticks_ago(31, car.speed)\nmin abs(input.steer)",
             kRule + "\nticks_ago(10, car.speed) < 1000\nticks_at_least(2, 8, car.speed > 1)\nsum_ticks(16, car.speed) > 1\n"
                     "max_ticks(16, car.speed) > 1"},
            {"look-back-nested", 8000, 1000, 7500, 1000, 8000, kPlainTarget,
             kRule + "\nmax_ticks(8, sum_ticks(8, ticks_ago(4, car.speed))) > 1"},
    };
}

struct Engine {
    PhysicsBackend backend;
    std::uint32_t parallel;
};

struct Times {
    double processor = 0.0, real = 0.0;
};

Times Run(const SearchRequest &request, std::uint64_t attempts, std::optional<SearchResult> *result) {
    SearchRunControl control;
    control.iterationLimit = attempts;
    control.sampleBestTimeline = control.sampleImprovementTimelines = false;
    const auto started = std::chrono::steady_clock::now();
    const auto clock = std::clock();
    result->emplace(RunSearch(request, &control));
    if ((*result)->iterations < attempts) throw std::runtime_error("the search stopped early");
    return {static_cast<double>(std::clock() - clock) / CLOCKS_PER_SEC,
            std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count()};
}

void Measure(const Case &test, const Engine &engine, const char *packs, const char *replay, const std::string &inputs,
             std::uint64_t few, std::uint64_t all, const std::optional<std::string> &promote) {
    SearchRequest request{packs, replay};
    request.backend = engine.backend;
    request.parallelSampleCount = engine.parallel;
    request.simulationHorizonMs = static_cast<std::uint32_t>(test.horizonMs);
    request.baseInputCommands = ParseInputScript(inputs).commands;
    const auto *const algorithm = FindSearchAlgorithm(kBasicBruteForceSearchId);
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    const auto *const target = FindEvaluationTarget(test.target.empty() ? kVelocityEvaluationId : kScriptedTargetEvaluationId);
    if (algorithm == nullptr || insertion == nullptr || target == nullptr) throw std::runtime_error("missing search parts");
    request.searchAlgorithm = {algorithm->id, algorithm->defaultSettings};
    request.searchAlgorithm.settings["autoPromoteBest"] = promote ? "true" : "false";
    if (promote) {
        const auto collect = request.searchAlgorithm.settings.find("collectAttempts");
        if (collect != request.searchAlgorithm.settings.end()) collect->second = *promote;
        else if (*promote != "0") throw std::runtime_error("this build has no attempts before building on the best");
    }
    request.modifiers = {{insertion->id, insertion->defaultSettings}};
    auto &pass = request.modifiers.front().settings;
    pass["seed"] = "8413";
    pass["minTimeMs"] = std::to_string(test.changeFromMs);
    pass["maxTimeMs"] = std::to_string(test.changeToMs);
    pass["steerMinCount"] = "1";
    pass["steerMaxCount"] = "3";
    request.evaluationTarget = {target->id, target->defaultSettings};
    request.evaluationTarget.settings["minTimeMs"] = std::to_string(test.scoreFromMs);
    request.evaluationTarget.settings["maxTimeMs"] = std::to_string(test.scoreToMs);
    if (!test.target.empty()) request.evaluationTarget.settings["script"] = test.target;
    if (!test.conditions.empty()) {
        const auto compiled = CompileConditionScript(test.conditions);
        if (!compiled.program) {
            std::cout << test.name << " not in this build: " << compiled.error.value_or("") << '\n';
            return;
        }
        request.condition = compiled.program;
    }
    std::optional<SearchResult> result;
    // A graphics card's first run of a build was seen to take seconds longer: it is not counted.
    Run(request, few, &result);
    const auto setup = Run(request, few, &result);
    const auto whole = Run(request, all, &result);
    const auto attempts = static_cast<double>(all - few);
    std::cout << std::fixed << std::setprecision(1) << test.name << ' ' << all - few << ' '
              << attempts / (whole.processor - setup.processor) << ' ' << attempts / (whole.real - setup.real) << ' '
              << std::defaultfloat << std::setprecision(17) << result->bestScore << ' ' << result->winningIterationIndex.value_or(0u)
              << std::endl;
}
}  // namespace

int main(int argc, char **argv) {
    if (argc < 6) {
        std::cerr << "usage: forevertas-look-back-benchmark (cpu|cuda|hip) PACKS REPLAY FEW ALL [promote=N] [CASE...]\n"
                     "FEW and ALL: the attempts of the two runs (whole batches on a GPU: 4096 at a time)\n"
                     "promote=N: with Build on each new best, after every N attempts (0: at once); without it the base stays\n";
        return 2;
    }
    try {
        const std::string mode = argv[1];
        Engine engine{PhysicsBackend::OptimizedCpu, 1u};
        if (mode == "cuda") engine = {PhysicsBackend::Cuda, 4096u};
        else if (mode == "hip") engine = {PhysicsBackend::Hip, 4096u};
        else if (mode != "cpu") throw std::invalid_argument("unknown engine " + mode);
        const auto few = std::stoull(argv[4]), all = std::stoull(argv[5]);
        if (few == 0u || few >= all) throw std::invalid_argument("FEW must be from 1 to below ALL");
        const std::string inputs = ExtractReplayInputScript(argv[2], argv[3]);
        std::vector<std::string> names(argv + 6, argv + argc);
        std::optional<std::string> promote;
        const std::string option = "promote=";
        if (!names.empty() && names.front().rfind(option, 0u) == 0u) {
            promote = names.front().substr(option.size());
            names.erase(names.begin());
        }
        for (const Case &test : Cases()) {
            bool wanted = names.empty();
            for (const std::string &name : names) wanted = wanted || test.name == name;
            if (wanted) Measure(test, engine, argv[2], argv[3], inputs, few, all, promote);
        }
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
