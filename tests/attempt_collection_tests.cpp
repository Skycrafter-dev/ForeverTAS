// "Build on each new best" with attempts to collect first: on every engine
// the search must do what separate searches do by hand, each from the best
// run of the ones before it.
#include "app/remote/ordered_wire.h"
#include "conditions/condition_program.h"
#include "mutations/input_event_formatter.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "searches/algorithm_registry.h"
#include "searches/attempt_collections.h"
#include "searches/ordered_cpu_admission.h"
#include "searches/search_runner.h"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace forevertas;

constexpr std::uint64_t kCollect = 40u, kAttempts = 180u;   // (the last collection ends early)

void Check(bool okay, const std::string &why) {
    if (!okay) throw std::runtime_error(why);
}

struct Route {
    PhysicsBackend backend = PhysicsBackend::OptimizedCpu;
    // attempts at a time, or threads: the result may not depend on them
    std::vector<std::uint32_t> atOnce;
};

Route ParseRoute(const std::string &name) {
    using B = PhysicsBackend;
    if (name == "cpu") return {B::MultiThreadedCpu, {2u, 5u}};
    if (name == "cuda") return {B::Cuda, {16u, 64u}};
    if (name == "hip") return {B::Hip, {16u, 64u}};
    throw std::invalid_argument("unknown route " + name);
}

SearchRequest Request(const char *packs, const char *replay, const char *strategy, bool custom) {
    SearchRequest request{packs, replay};
    request.simulationHorizonMs = 1700u;
    request.calibrateCudaParallelSampleCount = false;
    request.baseInputCommands = ParseInputScript("0.00 press up\n0.60 steer 9000\n0.90 steer -14000\n1.10 steer 0").commands;
    request.searchAlgorithm = {strategy, FindSearchAlgorithm(strategy)->defaultSettings};
    request.searchAlgorithm.settings["autoPromoteBest"] = "true";
    request.searchAlgorithm.settings["collectAttempts"] = std::to_string(kCollect);
    OptionConfiguration pass{kInputInsertionModifierId, FindModifier(kInputInsertionModifierId)->defaultSettings};
    for (const auto &[key, value] : {std::pair{"seed", "9"}, {"minTimeMs", "500"}, {"maxTimeMs", "1400"},
                                     {"steerMode", "absolute"}, {"steerMaxCount", "1"}})
        pass.settings[key] = value;
    request.modifiers = {pass};
    const char *const target = custom ? kScriptedTargetEvaluationId : kVelocityEvaluationId;
    request.evaluationTarget = {target, FindEvaluationTarget(target)->defaultSettings};
    auto &goal = request.evaluationTarget.settings;
    goal["minTimeMs"] = goal["maxTimeMs"] = "1500";
    if (custom) {
        goal["script"] = "max car.velocity.z + 0.1 * car.z";
    } else {
        // (sideways speed: many attempts improve it a little)
        goal["mode"] = "projected";
        goal["directionX"] = goal["directionY"] = "0";
        goal["directionZ"] = "1";
    }
    return request;
}

SearchRunControl Bounded(std::uint64_t attempts, std::uint64_t first = 0u) {
    SearchRunControl control;
    control.iterationLimit = attempts;
    control.iterationIndexOffset = first;
    control.sampleBestTimeline = control.sampleImprovementTimelines = false;
    control.reuseLoadedSandbox = true;
    return control;
}

bool SameInputs(const std::vector<SandboxInputEvent> &a, const std::vector<SandboxInputEvent> &b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), SameInputEvent);
}

void SameRun(const SearchResult &expected, const SearchResult &actual, const std::string &what) {
    std::ostringstream text;
    text << std::setprecision(17) << what << ": attempt " << expected.winningIterationIndex.value_or(0u) << " / "
         << actual.winningIterationIndex.value_or(0u) << ", score " << expected.bestScore << " / " << actual.bestScore
         << ", attempts made " << expected.iterations << " / " << actual.iterations;
    Check(expected.iterations == actual.iterations && expected.winningIterationIndex == actual.winningIterationIndex &&
                  expected.bestScore == actual.bestScore && SameInputs(expected.bestInputs, actual.bestInputs),
          text.str());
}

// One search for each collection, from the best run of those before it.
SearchResult ByHand(SearchRequest request) {
    request.backend = PhysicsBackend::OptimizedCpu;
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    std::optional<SearchResult> best;
    unsigned bases = 0u;
    for (std::uint64_t first = 0u; first < kAttempts; first += kCollect) {
        auto control = Bounded(std::min(kCollect, kAttempts - first), first);
        auto result = RunSearch(request, &control);
        if (result.winnerSource != SearchWinnerSource::Mutation) continue;
        const auto script = ParseInputScript(FormatInputScript(result.bestInputs));
        Check(static_cast<bool>(script), "the best inputs do not parse");
        request.baseInputCommands = script.commands;
        best = std::move(result);
        ++bases;
    }
    Check(best && bases >= 2u, "the fixture improves in fewer than two collections");
    best->iterations = kAttempts;
    return std::move(*best);
}

SearchResult Run(SearchRequest request, PhysicsBackend backend, std::uint32_t atOnce, SearchRunControl control) {
    request.backend = backend;
    request.parallelSampleCount = atOnce;
    return RunSearch(request, &control);
}

void SameAsByHand(const char *packs, const char *replay, const Route &route) {
    for (const bool custom : {false, true}) {
        const auto request = Request(packs, replay, kBasicBruteForceSearchId, custom);
        const auto expected = ByHand(request);
        std::cout << (custom ? "custom" : "velocity") << ": attempt " << *expected.winningIterationIndex << ", score "
                  << std::setprecision(12) << expected.bestScore << std::endl;
        if (route.backend == PhysicsBackend::MultiThreadedCpu) {
            SameRun(expected, Run(request, PhysicsBackend::OptimizedCpu, 1u, Bounded(kAttempts)), "one thread");
            SameRun(expected, Run(request, PhysicsBackend::Reference, 1u, Bounded(kAttempts)), "reference");
        }
        for (const std::uint32_t atOnce : route.atOnce)
            SameRun(expected, Run(request, route.backend, atOnce, Bounded(kAttempts)), std::to_string(atOnce) + " at once");
    }
}

// Tree and Adaptive draw their attempts otherwise on every engine: here only the same search twice, and in batches
// of another size where that may not matter.
void SameTwice(const char *packs, const char *replay, const Route &route) {
    for (const char *const strategy : {kBasicBruteForceSearchId, kTreeSearchId, kAdaptiveEscalationSearchId}) {
        auto request = Request(packs, replay, strategy, false);
        const bool trees = route.backend == PhysicsBackend::MultiThreadedCpu &&
                strategy != std::string(kBasicBruteForceSearchId);
        const bool otherSize = !trees && strategy != std::string(kAdaptiveEscalationSearchId);
        if (trees && strategy == std::string(kTreeSearchId)) request.searchAlgorithm.settings["flatWorkerCount"] = "1";
        const auto one = Run(request, route.backend, route.atOnce.back(), Bounded(kAttempts));
        Check(one.iterations == kAttempts && one.winnerSource == SearchWinnerSource::Mutation,
              std::string(strategy) + ": no improvement");
        const auto two = Run(request, route.backend, otherSize ? route.atOnce.front() : route.atOnce.back(), Bounded(kAttempts));
        SameRun(one, two, strategy);
        std::cout << strategy << ": attempt " << *one.winningIterationIndex << ", score " << one.bestScore << std::endl;
    }
}

// A part of a larger search (a group's machine) and several devices take the search's best at their next collection.
void SharedBest(const char *packs, const char *replay) {
    auto request = Request(packs, replay, kBasicBruteForceSearchId, false);
    const auto given = ByHand(request).bestInputs;
    const std::uint64_t first = std::uint64_t{1} << 44u;
    auto from = request;
    from.baseInputCommands = ParseInputScript(FormatInputScript(given)).commands;
    const auto expected = Run(from, PhysicsBackend::OptimizedCpu, 1u, Bounded(kCollect / 2u, first));
    auto control = Bounded(kCollect / 2u, first);
    control.promotedBaselineInputs = [&]() -> std::optional<std::vector<SandboxInputEvent>> { return given; };
    if (expected.winnerSource == SearchWinnerSource::Mutation) {
        SameRun(expected, Run(request, PhysicsBackend::OptimizedCpu, 1u, control), "a shared best, one thread");
        SameRun(expected, Run(request, PhysicsBackend::MultiThreadedCpu, 3u, control), "a shared best, three threads");
    } else {
        throw std::runtime_error("the fixture does not improve the shared best");
    }
    request.parallelSampleCount = 2u;
    const std::vector<SearchDevice> devices{{PhysicsBackend::OptimizedCpu, 1u, false, "a"},
                                            {PhysicsBackend::MultiThreadedCpu, 2u, false, "b"}};
    auto bound = Bounded(kAttempts);
    const auto result = RunSearchOnDevices(request, devices, [](const SearchRequest &work, const SearchRunControl *share) {
        SearchRequest here = work;
        here.remoteDevice.clear();
        SearchRunControl own = *share;
        own.reuseLoadedSandbox = false;
        return RunSearch(here, &own);
    }, &bound);
    Check(result.iterations == kAttempts && result.winnerSource == SearchWinnerSource::Mutation, "two devices");
}

SearchLiveUpdate Sample(double score, std::int64_t time) {
    SearchLiveUpdate value;
    value.bestScore = score;
    value.winnerSource = time == 0 ? SearchWinnerSource::Baseline : SearchWinnerSource::Mutation;
    value.bestInputs.resize(1u);
    value.bestInputs.front().timeMs = static_cast<std::int32_t>(time);
    return value;
}

// Last-improvement conditions: what counts is accepted at once, what the attempts change stays until the collection ends.
void Ledger() {
    const auto better = [](const SearchLiveUpdate &a, const SearchLiveUpdate &b) { return a.bestScore > b.bestScore; };
    OrderedCpuAdmission queue(10u, 4u, std::nullopt, AttemptCollections{4u});   // (collections 8-11, 12-15, ...)
    queue.Seed(Sample(0.0, 0), 1.0);
    const auto a = *queue.TryLease(), b = *queue.TryLease();
    Check(a.id == 10u && b.id == 11u && !queue.TryLease(), "an attempt of the next collection was given early");
    Check(queue.Complete(a, Sample(1.0, 10), better, 2.0), "the improvement was not accepted");
    const auto again = *queue.TryLease();
    Check(again.id == 11u && again.accepted->bestScore == 1.0 && again.BaseInputs().front().timeMs == 0 &&
                  again.BaseEpoch() == 0u && again.epoch == 1u && !queue.TryLease(),
          "the base changed inside a collection");
    Check(!queue.Complete(again, std::nullopt, better, 3.0), "an empty attempt was accepted");
    const auto next = *queue.TryLease(), after = *queue.TryLease();
    Check(next.id == 12u && next.BaseInputs().front().timeMs == 10 && next.BaseEpoch() == 1u && after.id == 13u,
          "the next collection does not start from the best");
    Check(queue.Complete(next, Sample(2.0, 20), better, 4.0) && queue.AcceptedUnder()->BaseInputs().front().timeMs == 10 &&
                  queue.TryLease()->BaseInputs().front().timeMs == 10,
          "an accepted attempt lost the base it was made from");
    OrderedCpuAdmission off(10u, 4u, std::nullopt);
    off.Seed(Sample(0.0, 0), 1.0);
    const auto first = *off.TryLease();
    Check(off.Complete(first, Sample(1.0, 10), better, 2.0) && off.TryLease()->BaseInputs().front().timeMs == 10 &&
                  off.TryLease()->BaseEpoch() == 1u, "without collecting, the base is not the accepted run");
}

void Threads() {
    using Bests = std::vector<std::optional<SearchLiveUpdate>>;
    CollectingThreads threads(3u, [](const Bests &bests) -> std::optional<std::vector<SandboxInputEvent>> {
        const SearchLiveUpdate *best = nullptr;
        for (const auto &one : bests)
            if (one && (!best || one->bestScore > best->bestScore)) best = &*one;
        if (!best) return std::nullopt;
        return best->bestInputs;
    });
    const auto never = [] { return false; };
    Check(!threads.Enter(0u, 0u, std::nullopt, never), "the first collection has another base");
    std::vector<std::int32_t> got(3u, -1);
    std::vector<std::thread> run;
    for (std::uint32_t index = 0u; index < 3u; ++index)
        run.emplace_back([&, index] {
            std::this_thread::sleep_for(std::chrono::milliseconds(15 * index));
            const auto base = threads.Enter(index, 1u, Sample(index == 1u ? 5.0 : 1.0, 10 * (index + 1)), never);
            if (base) got[index] = base->front().timeMs;
        });
    for (auto &one : run) one.join();
    Check(got == std::vector<std::int32_t>{20, 20, 20}, "the threads do not get the same base");
    // (a thread that ended, or one that is told to stop, holds nobody up)
    threads.Leave(0u);
    bool stopped = false;
    std::thread waits([&] { stopped = !threads.Enter(1u, 2u, std::nullopt, [] { return true; }); });
    waits.join();
    Check(stopped, "a thread waits after the search was stopped");
    Check(threads.Enter(2u, 2u, Sample(9.0, 70), never)->front().timeMs == 70, "the last thread was held up");
}

void Wire(const char *packs, const char *replay) {
    auto request = Request(packs, replay, kBasicBruteForceSearchId, false);
    auto compiled = CompileConditionScript("car.speed > last_improvement.speed - 1");
    Check(compiled.program.has_value(), "the condition does not compile");
    request.condition = std::move(compiled.program);
    auto accepted = Sample(3.0, 10);
    accepted.winningIterationIndex = 6u;
    std::vector<NativeConditionReading> readings;
    for (const auto source : request.condition->LastImprovementReads()) readings.push_back({source, {}});
    accepted.orderedReadings = std::make_shared<const std::vector<NativeConditionReading>>(readings);
    OrderedCpuAttempt lease{7u, 2u, std::make_shared<const SearchLiveUpdate>(accepted), 4.0};
    const auto plain = app::remote::DecodeOrderedLease(app::remote::EncodeOrderedLease(lease), request);
    Check(!plain.collectedBase && plain.BaseEpoch() == 2u, "a lease without a base of its own got one");
    lease.collectedBase = std::make_shared<const std::vector<SandboxInputEvent>>(Sample(0.0, 30).bestInputs);
    lease.baseEpoch = 1u;
    auto object = app::remote::EncodeOrderedLease(lease);
    const auto sent = app::remote::DecodeOrderedLease(object, request);
    Check(sent.id == 7u && sent.epoch == 2u && sent.BaseEpoch() == 1u && SameInputs(sent.BaseInputs(), lease.BaseInputs()),
          "a lease's base changed on the way");
    object.insert("baseEpoch", "2");
    bool refused = false;
    try {
        (void)app::remote::DecodeOrderedLease(object, request);
    } catch (const std::exception &) {
        refused = true;
    }
    Check(refused, "a base newer than the accepted run was taken");
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 4) {
        std::cerr << "usage: ROUTE PACKS REPLAY\n";
        return 2;
    }
    try {
        const Route route = ParseRoute(argv[1]);
        if (std::string_view(argv[1]) == "cpu") {
            Ledger();
            Threads();
            Wire(argv[2], argv[3]);
            SharedBest(argv[2], argv[3]);
        }
        SameAsByHand(argv[2], argv[3], route);
        SameTwice(argv[2], argv[3], route);
        std::cout << argv[1] << ": the base changes only after its attempts" << std::endl;
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
