// Conditions that read the last improvement's car, with Basic, Tree and
// Adaptive search on one engine: every engine must make the attempts the
// exact CPU makes, input for input, and accept the same ones.
#include "conditions/condition_program.h"
#include "mutations/input_event_formatter.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"
#include "searches/segment_attempts.h"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace forevertas;

void Check(bool okay, const std::string &why) {
    if (!okay) throw std::runtime_error(why);
}

struct Route {
    PhysicsBackend backend = PhysicsBackend::OptimizedCpu;
    std::uint32_t atOnce = 1u;
    // Several devices with one shared order, each a search of its own here.
    std::vector<PhysicsBackend> devices;
};

Route ParseRoute(const std::string &name) {
    using B = PhysicsBackend;
    if (name == "cpu") return {B::OptimizedCpu, 1u, {}};
    if (name == "reference") return {B::Reference, 1u, {}};
    if (name == "multi") return {B::MultiThreadedCpu, 4u, {}};
    if (name == "devices") return {B::OptimizedCpu, 1u, {B::OptimizedCpu, B::OptimizedCpu}};
    if (name == "cuda") return {B::Cuda, 64u, {}};
    if (name == "hip") return {B::Hip, 64u, {}};
    if (name == "cuda-devices") return {B::OptimizedCpu, 1u, {B::Cuda, B::OptimizedCpu}};
    if (name == "hip-devices") return {B::OptimizedCpu, 1u, {B::Hip, B::OptimizedCpu}};
    throw std::invalid_argument("unknown route " + name);
}

struct Case {
    std::string name;
    std::string strategy;
    bool custom = false;
    bool promote = false;
    // Keyboard steering before the first change: the held key must not
    // decide what counts after a changed segment.
    bool keyboardBefore = false;
    // Improving the base only after that many attempts.
    const char *collect = "0";
};

SearchRequest Request(const char *packs, const char *replay, const Case &test) {
    SearchRequest request{packs, replay};
    request.simulationHorizonMs = 2100u;
    request.calibrateCudaParallelSampleCount = false;
    const std::string history = test.keyboardBefore ? "0.30 press left\n0.42 rel left\n0.50 press right\n0.60 rel right\n" : "";
    const auto base = ParseInputScript("0.00 press up\n" + history +
            "0.90 steer 9000\n1.12 steer -14000\n1.15 rel up\n1.21 press up\n1.33 steer 4000\n1.44 press down\n"
            "1.49 rel down\n1.60 steer 0");
    Check(static_cast<bool>(base), "the base inputs do not parse");
    request.baseInputCommands = base.commands;
    const auto *const strategy = FindSearchAlgorithm(test.strategy);
    Check(strategy != nullptr, "missing search algorithm");
    request.searchAlgorithm = {strategy->id, strategy->defaultSettings};
    auto &settings = request.searchAlgorithm.settings;
    settings["autoPromoteBest"] = test.promote ? "true" : "false";
    settings["collectAttempts"] = test.collect;
    if (test.strategy == kTreeSearchId) {
        settings["segmentCount"] = "6";
        settings["branchedSegmentCount"] = "2";
        // (what only trees have: ignored in this mode, whatever it is)
        settings["flatWorkerCount"] = "1";
    } else if (test.strategy == kAdaptiveEscalationSearchId) {
        settings["segmentCount"] = "3";
        settings["escalateAfterTrees"] = "1";
    }
    const auto add = [&](const char *id, std::initializer_list<std::pair<const char *, const char *>> values) {
        const auto *const pass = FindModifier(id);
        Check(pass != nullptr, "missing pass");
        OptionConfiguration made{pass->id, pass->defaultSettings};
        made.settings["minTimeMs"] = "900";
        made.settings["maxTimeMs"] = "1700";
        for (const auto &[key, value] : values) made.settings[key] = value;
        request.modifiers.push_back(std::move(made));
    };
    add(kExistingEventPerturbationModifierId, {{"seed", "77"}, {"maxTimeShiftMs", "60"}});
    add(kInputInsertionModifierId, {{"seed", "9"}, {"minTimeMs", "940"}, {"steerMode", "absolute"}, {"steerMaxCount", "1"},
                                    {"accelerateEnabled", "true"}, {"brakeEnabled", "true"}, {"brakeMaxHoldMs", "60"},
                                    {"accelerateMaxHoldMs", "60"}});
    add(kSmoothSteeringModifierId, {{"seed", "31"}, {"maxTimeMs", "1500"}, {"radiusMs", "80"}});
    add(kInputDeletionModifierId, {{"seed", "5"}, {"steerMaxCount", "1"}, {"minTimeMs", "1100"}});
    const auto *const target = FindEvaluationTarget(test.custom ? kScriptedTargetEvaluationId : kVelocityEvaluationId);
    Check(target != nullptr, "missing target");
    request.evaluationTarget = {target->id, target->defaultSettings};
    auto &goal = request.evaluationTarget.settings;
    goal["minTimeMs"] = "1900";
    goal["maxTimeMs"] = "1950";
    if (test.custom) {
        goal["script"] = "max car.velocity.z + 0.1 * car.z";
    } else {
        // (sideways speed: many attempts improve it a little)
        goal["mode"] = "projected";
        goal["directionX"] = goal["directionY"] = "0";
        goal["directionZ"] = "1";
    }
    return request;
}

void SetConditions(SearchRequest &request, const std::string &text) {
    auto compiled = CompileConditionScript(text);
    if (!compiled.program) throw std::runtime_error(compiled.error.value_or("the conditions do not compile"));
    request.condition = std::move(compiled.program);
}

std::string ConditionsOf(const Case &test) {
    // (the windows end after the scoring window)
    return test.custom ? "car.speed > last_improvement.speed - 1\nalways 1.96-2.00: car.speed > 1\n"
                         "once 1.70-1.95: car.speed > 1"
                       : "car.speed > last_improvement.speed - 1\ncar.z > last_improvement.z - 1";
}

SearchRunControl Bounded(std::uint64_t attempts) {
    SearchRunControl control;
    control.iterationLimit = attempts;
    control.sampleBestTimeline = control.sampleImprovementTimelines = false;
    control.reuseLoadedSandbox = true;
    return control;
}

SearchResult Run(SearchRequest request, const Route &route, SearchRunControl control) {
    request.backend = route.backend;
    request.parallelSampleCount = route.atOnce;
    if (route.devices.empty()) return RunSearch(request, &control);
    std::vector<SearchDevice> devices;
    for (const PhysicsBackend backend : route.devices)
        devices.push_back({backend, 1u, false, "device-" + std::to_string(devices.size())});
    return RunSearchOnDevices(request, devices, [](const SearchRequest &work, const SearchRunControl *share) {
        SearchRequest here = work;
        here.remoteDevice.clear();
        SearchRunControl own = *share;
        own.reuseLoadedSandbox = false;   // (two devices of one kind here)
        return RunSearch(here, &own);
    }, &control);
}

bool SameInputs(const std::vector<SandboxInputEvent> &a, const std::vector<SandboxInputEvent> &b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), SameInputEvent);
}

struct Row {
    std::optional<OrderedCpuAttempt> lease;
    std::optional<SearchLiveUpdate> result;
};

// Attempts asked for one at a time. The exact CPU's run chooses what each
// starts from; the other engines are given the same.
std::vector<Row> Attempts(const SearchRequest &request, const Route &route, const std::vector<Row> *same,
                          std::uint64_t count, bool promote) {
    std::vector<Row> rows;
    SearchRunControl control = Bounded(0u);
    control.iterationLimit.reset();
    std::shared_ptr<const SearchLiveUpdate> accepted;
    std::uint64_t epoch = 0u;
    control.leaseOrderedCpuAttempt = [&]() -> std::optional<OrderedCpuAttempt> {
        const std::uint64_t next = rows.size();
        if (next >= count) return std::nullopt;
        if (same) {
            rows.push_back({(*same)[next].lease, std::nullopt});
        } else {
            // (every tenth attempt or so becomes the one the next start from)
            if (promote && next != 0u && next % 9u == 0u) {
                for (auto row = rows.rbegin(); row != rows.rend(); ++row) {
                    if (!row->result) continue;
                    accepted = std::make_shared<const SearchLiveUpdate>(*row->result);
                    ++epoch;
                    break;
                }
            }
            rows.push_back({OrderedCpuAttempt{next, epoch, accepted, 1.0}, std::nullopt});
        }
        return rows.back().lease;
    };
    control.attemptCompleted = [&](std::optional<std::uint64_t> id, std::optional<SearchLiveUpdate> row) {
        if (!id) {
            Check(row.has_value(), "the base has no score");
            accepted = std::make_shared<const SearchLiveUpdate>(std::move(*row));
            return;
        }
        Check(!rows.empty() && rows.back().lease->id == *id, "an attempt that was not asked for");
        rows.back().result = std::move(row);
    };
    Route single = route;
    single.devices.clear();
    single.atOnce = 1u;
    if (route.backend == PhysicsBackend::MultiThreadedCpu) single.backend = PhysicsBackend::OptimizedCpu;
    (void)Run(request, single, control);
    Check(rows.size() == count, "the search ended early");
    return rows;
}

void SameAttempts(const char *packs, const char *replay, const Case &test, const Route &route, std::uint64_t count) {
    SearchRequest request = Request(packs, replay, test);
    SetConditions(request, "car.y > last_improvement.y - 1000");   // (every attempt has a result)
    const auto expected = Attempts(request, ParseRoute("cpu"), nullptr, count, test.promote);
    const auto actual = Attempts(request, route, &expected, count, test.promote);
    std::size_t changed = 0u;
    for (std::size_t index = 0u; index < expected.size(); ++index) {
        const auto &a = expected[index].result, &b = actual[index].result;
        const std::string which = "attempt " + std::to_string(index);
        Check(a.has_value() == b.has_value(), which + (a ? " has no result here" : " changed nothing on the CPU"));
        if (!a) continue;
        ++changed;
        if (!SameInputs(a->bestInputs, b->bestInputs))
            throw std::runtime_error(which + " has other inputs. CPU:\n" + FormatInputScript(a->bestInputs) +
                                     "\nhere:\n" + FormatInputScript(b->bestInputs));
        Check(a->bestScore == b->bestScore, which + " scores differently");
    }
    Check(changed > count / 2u, "most of the fixture's attempts change nothing");
}

void SameSearch(const char *packs, const char *replay, const Case &test, const Route &route, std::uint64_t count) {
    SearchRequest request = Request(packs, replay, test);
    SetConditions(request, ConditionsOf(test));
    const auto expected = Run(request, ParseRoute("cpu"), Bounded(count));
    const auto actual = Run(request, route, Bounded(count));
    Check(expected.mutationImprovementCount >= 2u, "the fixture accepts fewer than two attempts");
    std::cout << "  " << expected.mutationImprovementCount << " improvements, attempt "
              << expected.winningIterationIndex.value_or(0u) << ", score " << std::setprecision(12)
              << expected.bestScore << '\n';
    const auto differ = [&](const char *what) {
        std::ostringstream text;
        text << std::setprecision(17) << what << ": " << expected.winningIterationIndex.value_or(0u) << " / "
             << actual.winningIterationIndex.value_or(0u) << ", score " << expected.bestScore << " / " << actual.bestScore
             << ", improvements " << expected.mutationImprovementCount << " / " << actual.mutationImprovementCount;
        return text.str();
    };
    Check(actual.iterations == count && expected.iterations == count, differ("another number of attempts"));
    Check(expected.winningIterationIndex == actual.winningIterationIndex, differ("another attempt won"));
    Check(expected.mutationImprovementCount == actual.mutationImprovementCount, differ("other attempts were accepted"));
    Check(expected.bestScore == actual.bestScore && expected.bestEvaluationTimeMs == actual.bestEvaluationTimeMs,
          differ("another score"));
    Check(SameInputs(expected.bestInputs, actual.bestInputs), differ("other inputs"));
}

void Schedule() {
    TreeSearchSettings tree;
    tree.branchedSegmentCount = 2u;
    Check(SegmentSchedule(6u, tree).ChangedSegments(1000000u) == 2u, "Tree changed its number of segments");
    tree.branchedSegmentCount = 0u;
    Check(SegmentSchedule(6u, tree).ChangedSegments(0u) == 6u, "Tree 0 is not every segment");
    TreeSearchSettings adaptive;
    adaptive.escalateAfterTrees = 2u;
    const SegmentSchedule schedule(5u, adaptive);   // (2 trees of 2^5 attempts)
    const auto at = [&](std::uint64_t attempt) { return schedule.ChangedSegments(attempt); };
    Check(at(0u) == 1u && at(63u) == 1u && at(64u) == 2u && at(127u) == 2u && at(128u) == 4u && at(192u) == 5u &&
          at(std::numeric_limits<std::uint64_t>::max()) == 5u, "Adaptive widens at other attempts");
    Check(schedule.AttemptsAtThisCount(0u) == 64u && schedule.AttemptsAtThisCount(65u) == 63u &&
          schedule.AttemptsAtThisCount(500u) == std::numeric_limits<std::uint64_t>::max(), "a batch crosses a widening");
    Check(AttemptsSinceImprovement(7u, std::nullopt, 5u) == 2u && AttemptsSinceImprovement(9u, 8u, 5u) == 0u,
          "attempts are counted from another one");
}
}  // namespace

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "schedule") {
        try {
            Schedule();
            return 0;
        } catch (const std::exception &error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc != 4) {
        std::cerr << "usage: ROUTE PACKS REPLAY | schedule\n";
        return 2;
    }
    try {
        const Route route = ParseRoute(argv[1]);
        unsigned failed = 0u;
        std::vector<Case> cases;
        for (const char *strategy : {kBasicBruteForceSearchId, kTreeSearchId, kAdaptiveEscalationSearchId}) {
            cases.push_back({std::string(strategy) + ", velocity", strategy, false, false, true});
            cases.push_back({std::string(strategy) + ", custom, improving the base", strategy, true, true, false});
        }
        cases.push_back({"tree, keyboard, improving the base", kTreeSearchId, false, true, true});
        cases.push_back({"basic, custom, improving the base every 17 attempts", kBasicBruteForceSearchId, true, true, false, "17"});
        for (const Case &test : cases) {
            const auto started = std::chrono::steady_clock::now();
            std::cout << argv[1] << ": " << test.name << std::endl;
            try {
                if (route.devices.empty()) SameAttempts(argv[2], argv[3], test, route, 27u);
                SameSearch(argv[2], argv[3], test, route, 60u);
            } catch (const std::exception &error) {
                ++failed;
                std::cout << "  FAILED: " << error.what() << '\n';
            }
            std::cout << "  " << std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() << " s"
                      << std::endl;
        }
        if (failed != 0u) return 1;
        std::cout << argv[1] << ": the same attempts and improvements as the CPU's" << std::endl;
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
