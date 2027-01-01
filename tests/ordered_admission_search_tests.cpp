#include "conditions/condition_program.h"
#include "mutations/input_event_formatter.h"
#include "mutations/input_event_utils.h"
#include "mutations/replay_input_script.h"
#include "replay_file_io.h"
#include "searches/algorithm_registry.h"
#include "searches/cuda_search_configuration.h"
#include "searches/pack_files.h"
#include "searches/ordered_cpu_admission.h"
#include "searches/release_search_features.h"
#include "searches/search_runner.h"

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {

using namespace forevertas;
using namespace forevervalidator;
using namespace forevervalidator::experimental;

constexpr std::uint32_t kAttempts = 12u;

void Check(bool okay, const char *description) {
    if (!okay) throw std::runtime_error(description);
}

template <class Result>
auto Require(Result result) {
    if (!result) throw std::runtime_error(result.Error().diagnostic);
    return std::move(result).Value();
}

struct OpenedSearch {
    PhysicsSandbox box;
    PhysicsSandboxCudaSearchConfiguration cfg;
    PhysicsSandboxCudaSearchSession session;
};

struct Trace {
    std::vector<std::uint64_t> accepted;
    std::vector<std::vector<PhysicsSandboxCudaScoringReading>> scoringTrace;
    PhysicsSandboxCudaSearchBatch last;
    std::uint32_t extraWork = 0u;
};

OpenedSearch Open(const char *packs, const char *replay, SimulationBackend backend,
                  std::uint32_t width) {
    PhysicsSandboxOptions options;
    options.backend = backend;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = 1550u;
    auto box = Require(CreatePhysicsSandbox(Require(OpenSearchPacks(packs)), options));
    const ReplayIdentity identity{replay};
    const auto bytes = Require(ReadReplayFileUtf8(replay, identity));
    Require(box.LoadScenario({bytes.data(), bytes.size()}, identity));
    const auto parsed = ParseInputScript("0.00 press up");
    const auto inputs = BuildInputScriptBaseline(Require(box.ReadInputs()), parsed.commands, 10u);
    Check(!inputs.error, "ordered A12 input conversion failed");
    Require(box.ReplaceInputs(inputs.events));
    Require(box.AdvanceTicks(9u));

    PhysicsSandboxCudaSearchConfiguration cfg;
    cfg.maximumBatchSize = width;
    cfg.earliestMutationTimeMs = 100;
    cfg.evaluationStartTimeMs = cfg.evaluationEndTimeMs = 1500;
    cfg.captureBestState = false;
    cfg.orderedAdmission = true;
    using Field = PhysicsSandboxCudaConditionValue;
    cfg.scoringReadFields = {Field::Position, Field::Yaw, Field::Velocity, Field::Gear};
    // The target scores at 1500; final qualification occurs forty
    // milliseconds later. A capture from the end of the run is wrong.
    cfg.condition.emplace();
    using Opcode = PhysicsSandboxCudaConditionOpcode;
    cfg.condition->instructions = {
            {Opcode::Scalar, Field::Position, 2.0},
            {Opcode::Constant, {}, -1e9},
            {Opcode::GreaterOrEqual}};
    PhysicsSandboxCudaConditionWindow qualification;
    qualification.fromMs = 1510;
    qualification.toMs = 1540;
    qualification.instructions = {{PhysicsSandboxCudaConditionOpcode::Constant, {}, 1.0}};
    cfg.condition->windows.push_back(std::move(qualification));
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    const auto *const evaluator = FindEvaluationTarget(kScriptedTargetEvaluationId);
    Check(insertion != nullptr && evaluator != nullptr, "ordered A12 algorithms unavailable");
    auto pass = insertion->defaultSettings;
    pass["seed"] = "8415";
    pass["minTimeMs"] = "100";
    pass["maxTimeMs"] = "450";
    pass["steerMode"] = "absolute";
    pass["steerMinCount"] = pass["steerMaxCount"] = "1";
    pass["steerMinHoldMs"] = "90";
    pass["steerMaxHoldMs"] = "130";
    cfg.modifiers = BuildCudaModifiers({{insertion->id, pass}}, 10u);
    auto target = evaluator->defaultSettings;
    target["minTimeMs"] = target["maxTimeMs"] = "1500";
    target["script"] = "max abs(car.yaw - 1.57079632679)";
    const auto deviceTarget = BuildCudaEvaluator({evaluator->id, target}, 10u);
    Check(deviceTarget.has_value(), "ordered A12 target cannot run on the chosen engine");
    cfg.evaluator = *deviceTarget;

    auto session = Require(CreatePhysicsSandboxCudaSearchSession(box, cfg));
    return {std::move(box), std::move(cfg), std::move(session)};
}

// The batch an engine prepares ahead of its turn must not outlive what it was judged with. Each check runs a batch
// that follows another one of its size (so it was prepared ahead), and the same attempts asked for afresh.
void CheckBatchesPreparedAhead(const char *packs, const char *replay, SimulationBackend backend) {
    constexpr double anyHeight = -1e9, noHeight = 1e9;
    const auto open = [&] {
        auto search = Open(packs, replay, backend, kAttempts);
        Check(Require(search.session.EvaluateBaseline()).bestValid, "ordered search lacks a baseline");
        return search;
    };
    const auto same = [](const PhysicsSandboxCudaSearchBatch &a, const PhysicsSandboxCudaSearchBatch &b) {
        return a.bestChanged == b.bestChanged && a.admittedCandidateCount == b.admittedCandidateCount &&
               (!a.bestChanged || (a.bestCandidateId == b.bestCandidateId && a.bestScore == b.bestScore));
    };
    {   // the reference changes between the two batches
        auto fresh = open(), reused = open();
        Require(fresh.session.UpdateConditionConstants({{1u, anyHeight}}));
        const auto expected = Require(fresh.session.RunBatch(kAttempts, kAttempts));
        Check(expected.bestChanged, "the fixture's second batch has no improvement");
        Require(reused.session.UpdateConditionConstants({{1u, noHeight}}));
        Check(!Require(reused.session.RunBatch(0u, kAttempts)).bestChanged, "an excluded batch changed the best");
        Require(reused.session.UpdateConditionConstants({{1u, anyHeight}}));
        Check(same(expected, Require(reused.session.RunBatch(kAttempts, kAttempts))),
              "a batch was judged with the reference before the last change");
    }
    {   // the first batch improves, and its scoring tick is read, while the second is prepared
        auto fresh = open(), reused = open();
        for (auto *search : {&fresh, &reused})
            Check(Require(search->session.RunBatch(0u, kAttempts)).bestChanged, "the fixture's first batch has no improvement");
        // one attempt fewer: not the batch prepared ahead
        const auto expected = Require(fresh.session.RunBatch(kAttempts, kAttempts - 1u));
        const auto batch = Require(reused.session.RunBatch(kAttempts, kAttempts));
        Check(expected.bestChanged ? same(expected, batch)
                                   : !batch.bestChanged || batch.bestCandidateId == 2u * kAttempts - 1u,
              "reading the best's scoring tick changed the next batch");
    }
}

Trace Search(const char *packs, const char *replay, SimulationBackend backend,
             std::uint32_t width) {
    auto opened = Open(packs, replay, backend, width);
    auto &cfg = opened.cfg;
    auto &session = opened.session;
    using Field = PhysicsSandboxCudaConditionValue;
    const auto checkCapture = [&](const PhysicsSandboxCudaSearchBatch &batch) {
        const auto &v = batch.bestScoringReadings;
        Check(v.size() == cfg.scoringReadFields.size(), "incomplete native scoring reads");
        if (!v.empty()) {
            Check(std::equal(v.begin(), v.end(), cfg.scoringReadFields.begin(),
                             [](const auto &read, Field source) { return read.source == source; }) &&
                  v[0].vector && !v[1].vector && v[2].vector && !v[3].vector &&
                  std::abs(v[1].x - 1.57079632679) == batch.bestScore &&
                  batch.bestTimeMs == 1500.0,
                  "native capture did not use the judge's scoring tick");
        }
    };
    Trace result;
    result.last = Require(session.EvaluateBaseline());
    Check(result.last.bestValid, "ordered search lacks a baseline");
    checkCapture(result.last);
    result.scoringTrace.push_back(result.last.bestScoringReadings);
    const auto setReference = [&](const auto &readings) {
        const double lowerY = readings.empty() ? -1e9 : readings[0].y - 0.01;
        Require(session.UpdateConditionConstants({{1u, lowerY}}));
    };
    Check(!session.UpdateConditionConstants({{0u, 42.0}}), "non-constant instruction could be rewritten");
    Check(!session.UpdateConditionConstants({{1u, 42.0}, {1u, 43.0}}), "duplicate writes could be applied");
    Require(session.UpdateConditionConstants({{1u, 1e9}}));
    const auto excluded = Require(session.RunBatch(0u, width));
    Check(!excluded.bestChanged && excluded.admittedCandidateCount == width &&
          excluded.bestScoringReadings.empty(), "native update didn't exclude an entire batch");
    setReference(result.last.bestScoringReadings);
    for (std::uint64_t next = 0u; next < kAttempts;) {
        const auto offered = static_cast<std::uint32_t>(
                std::min<std::uint64_t>(width, kAttempts - next));
        auto batch = Require(session.RunBatch(next, offered));
        Check(!batch.cancelled && batch.candidateCount == offered &&
              batch.admittedCandidateCount > 0u && batch.admittedCandidateCount <= offered,
              "invalid logical admission prefix");
        if (batch.bestChanged) {
            Check(batch.bestIsMutation && batch.mutationImprovementCount == 1u &&
                  batch.bestCandidateId == next + batch.admittedCandidateCount - 1u,
                  "ordered search published a best outside the consumed prefix");
            result.accepted.push_back(*batch.bestCandidateId);
            checkCapture(batch);
            result.scoringTrace.push_back(batch.bestScoringReadings);
            setReference(batch.bestScoringReadings);
        } else {
            Check(batch.bestScoringReadings.empty(), "a stale capture was published as a new snapshot");
            Check(batch.admittedCandidateCount == offered && !batch.mutationImprovementCount,
                  "ordered search discarded candidates without a changed reference");
        }
        next += batch.admittedCandidateCount;
        result.extraWork += offered - batch.admittedCandidateCount;
        result.last = std::move(batch);
    }
    return result;
}

void CheckOrderedCpuLedger() {
    OrderedCpuAdmission o(42, 4, 4);
    Check(!o.TryLease(), "CPU lease escaped ahead of baseline");
    const auto sample = [](double score) {
        SearchLiveUpdate value;
        value.bestScore = score;
        return value;
    };
    const auto better = [](const SearchLiveUpdate &a, const SearchLiveUpdate &b) {
        return a.bestScore > b.bestScore;
    };
    o.Seed(sample(0.0), 1.0);
    const auto a = *o.TryLease(), b = *o.TryLease(), c = *o.TryLease(), d = *o.TryLease();
    Check(!o.TryLease() && !o.Complete(c, sample(30.0), better, 2.0) &&
          o.Admitted() == 0, "speculative CPU suffix became visible out of order");
    Check(o.Complete(a, sample(1.0), better, 3.0) && o.Admitted() == 1 &&
          !o.Complete(b, sample(20.0), better, 4.0) &&
          !o.Complete(d, sample(40.0), better, 4.0), "obsolete CPU epoch was not discarded");
    const auto e = *o.TryLease(), f = *o.TryLease(), g = *o.TryLease();
    Check(e.id == b.id && f.id == c.id && g.id == d.id && e.epoch != b.epoch &&
          e.accepted->bestScore == 1.0 && e.acceptedAtSeconds == 3.0,
          "CPU suffix was not leased-again with the new reference");
    Check(!o.Complete(g, std::nullopt, better, 4.0) &&
          !o.Complete(f, sample(0.0), better, 4.0) &&
          !o.Complete(e, std::nullopt, better, 4.0) &&
          o.Finished() && o.Admitted() == 4 && o.Improvements() == 1 && !o.TryLease(),
          "CPU gap fill, ordered budget, or empty draw accounting failed");
    OrderedCpuAdmission baselineOnly(42, 4, 0u);
    baselineOnly.Seed(sample(7.0), 1.0);
    Check(baselineOnly.Finished() && baselineOnly.Accepted()->bestScore == 7.0 && !baselineOnly.TryLease(),
          "baseline-only search issued mutations");
    OrderedCpuAdmission top(std::numeric_limits<std::uint64_t>::max() - 1u, 2, std::nullopt);
    top.Seed(sample(0.0), 1.0);
    const auto final = *top.TryLease();
    Check(!top.Complete(final, std::nullopt, better, 1.0) && top.Finished() && !top.TryLease(),
          "CPU candidate sequence overflow did not stop");
}

SearchResult SmokeLastImprovement(const char *packs, const char *replay, std::string_view mode,
                                  bool promote = false, bool plain = false) {
    SearchRequest request{packs, replay};
    request.backend = mode == "cuda" ? PhysicsBackend::Cuda :
                      mode == "hip" ? PhysicsBackend::Hip :
                      mode == "multi" ? PhysicsBackend::MultiThreadedCpu :
                      mode == "reference" ? PhysicsBackend::Reference : PhysicsBackend::OptimizedCpu;
    request.parallelSampleCount = 4u;
    request.calibrateCudaParallelSampleCount = false;
    request.simulationHorizonMs = 1550u;
    request.baseInputCommands = ParseInputScript("0.00 press up").commands;
    request.searchAlgorithm.settings["autoPromoteBest"] = promote ? "true" : "false";
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    const auto *const evaluator = FindEvaluationTarget(plain ? kVelocityEvaluationId : kScriptedTargetEvaluationId);
    Check(insertion != nullptr && evaluator != nullptr, "causal smoke algorithms unavailable");
    auto pass = insertion->defaultSettings;
    pass["seed"] = "8413";
    pass["minTimeMs"] = "100";
    pass["maxTimeMs"] = "450";
    pass["steerMode"] = "absolute";
    pass["steerMinCount"] = pass["steerMaxCount"] = "1";
    pass["steerMinHoldMs"] = "90";
    pass["steerMaxHoldMs"] = "130";
    request.modifiers = {{insertion->id, pass}};
    auto target = evaluator->defaultSettings;
    target["minTimeMs"] = target["maxTimeMs"] = "1500";
    if (!plain) {
        target["script"] = "max abs(car.yaw - 1.57079632679)";
    } else {
        // Total speed prefers the unsteered base on this short fixture.
        // Ask for lateral speed so the ordinary (noncustom) evaluator
        // also produces a mutation and publishes an actual new reference.
        target["mode"] = "projected";
        target["directionX"] = target["directionY"] = "0";
        target["directionZ"] = "1";
    }
    request.evaluationTarget = {evaluator->id, target};
    auto compiled = CompileConditionScript(
            "car.y >= last_improvement.y - 0.01\n"
            "always 1.51-1.54: car.y > 0");
    Check(compiled.program.has_value(), "causal smoke condition didn't compile");
    request.condition = std::move(compiled.program);
    SearchRunControl bound;
    bound.iterationLimit = kAttempts;
    bound.sampleBestTimeline = false;
    bound.sampleImprovementTimelines = false;
    const auto result = RunSearch(request, &bound);
    Check(result.winningIterationIndex.has_value() && result.iterations == kAttempts &&
          result.bestEvaluationTimeMs == 1500.0 && std::isfinite(result.bestScore),
          "full causal search did not return a bounded real A12 winner");
    const auto &car = result.bestState.car;
    std::cout << std::setprecision(17) << mode << ": full last-improvement search; " << result.iterations
              << " draws, winner "
              << (result.winningIterationIndex ? std::to_string(*result.winningIterationIndex) : "baseline")
              << ", " << result.mutationImprovementCount << " accepted improvements"
              << ", score " << result.bestScore << ", sampled " << result.bestState.timeMs
              << ", position (" << car.position.x << ',' << car.position.y << ',' << car.position.z
              << "), velocity (" << car.linearSpeed.x << ',' << car.linearSpeed.y << ',' << car.linearSpeed.z << ')';
    std::cout << '\n' << FormatInputScript(result.bestInputs) << '\n';
    return result;
}

void EqualExact(const SearchResult &a, const SearchResult &b) {
    const auto sameVector = [](const Vector3 &x, const Vector3 &y) {
        return x.x == y.x && x.y == y.y && x.z == y.z;
    };
    Check(a.winnerSource == b.winnerSource && a.winningIterationIndex == b.winningIterationIndex &&
          a.bestScore == b.bestScore && a.bestEvaluationTimeMs == b.bestEvaluationTimeMs &&
          a.bestState.timeMs == b.bestState.timeMs &&
          sameVector(a.bestState.car.position, b.bestState.car.position) &&
          sameVector(a.bestState.car.linearSpeed, b.bestState.car.linearSpeed) &&
          a.bestState.car.rotationX == b.bestState.car.rotationX &&
          a.bestState.car.rotationY == b.bestState.car.rotationY &&
          a.bestState.car.rotationZ == b.bestState.car.rotationZ &&
          a.bestState.car.rotationW == b.bestState.car.rotationW &&
          a.objectiveScores == b.objectiveScores && a.metricValues == b.metricValues &&
          a.mutationImprovementCount == b.mutationImprovementCount &&
          std::equal(a.bestInputs.begin(), a.bestInputs.end(), b.bestInputs.begin(), b.bestInputs.end(), SameInputEvent),
          "parallel last-improvement search changed the serial winner or admissions");
}


}  // namespace

int main(int argc, char **argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--ledger") {
        try {
            CheckOrderedCpuLedger();
            std::cout << "ordered CPU ledger: out-of-order results, stale epoch, budget and exhaustion passed\n";
            return 0;
        } catch (const std::exception &error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 5 && std::string_view(argv[1]) == "--full") {
        if (!release_search::kLastImprovementCar) return 77;
        try {
            const std::string_view mode = argv[2];
            if (mode == "cpu-matrix") {
                for (const bool plain : {false, true}) {
                    for (const bool promote : {false, true}) {
                        const auto a = SmokeLastImprovement(argv[3], argv[4], "cpu", promote, plain);
                        EqualExact(a, SmokeLastImprovement(argv[3], argv[4], "multi", promote, plain));
                        EqualExact(a, SmokeLastImprovement(argv[3], argv[4], "reference", promote, plain));
                    }
                }
            } else if (mode == "rtx" || mode == "radeon") {
                SmokeLastImprovement(argv[3], argv[4], mode == "rtx" ? "cuda" : "hip");
            } else {
                SmokeLastImprovement(argv[3], argv[4], mode);
            }
            return 0;
        } catch (const std::exception &error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc != 4) return 2;
    const std::string_view mode = argv[1];
    if (mode != "cuda" && mode != "hip") return 2;
    try {
        const auto backend = mode == "cuda" ? SimulationBackend::Cuda : SimulationBackend::Hip;
        CheckBatchesPreparedAhead(argv[2], argv[3], backend);
        const auto one = Search(argv[2], argv[3], backend, 1u);
        const auto group = Search(argv[2], argv[3], backend, kAttempts);
        for (const auto *run : {&one, &group}) {
            std::cout << (run == &one ? "one at a time:" : "in groups:");
            for (const auto id : run->accepted) std::cout << ' ' << id;
            std::cout << "; " << run->extraWork << " repeated; best " << run->last.bestScore << std::endl;
        }
        Check(one.accepted.size() >= 2u && group.extraWork > 0u,
              "the A12 fixture needs two improvements, and attempts judged again after one");
        Check(one.accepted == group.accepted &&
              one.last.bestScore == group.last.bestScore &&
              one.last.bestTimeMs == group.last.bestTimeMs &&
              one.last.bestInputs.size() == group.last.bestInputs.size() &&
              std::equal(one.last.bestInputs.begin(), one.last.bestInputs.end(),
                         group.last.bestInputs.begin(), SameInputEvent),
              "A12 ordered suffix replays diverged from one-at-a-time admission");
        Check(one.scoringTrace.size() == group.scoringTrace.size(), "missing accepted snapshots in batched run");
        for (std::size_t i = 0u; i < one.scoringTrace.size(); ++i) {
            const auto &a = one.scoringTrace[i];
            const auto &b = group.scoringTrace[i];
            Check(a.size() == b.size() &&
                  std::equal(a.begin(), a.end(), b.begin(), [](const auto &x, const auto &y) {
                      return x.source == y.source && x.vector == y.vector &&
                             x.x == y.x && x.y == y.y && x.z == y.z;
                  }), "the scoring snapshot changed with batch width");
        }
        std::cout << mode << ": " << one.accepted.size() << " arrivals in identical order;"
                  << ' ' << group.extraWork << " speculative evaluations repeated; final candidate "
                  << *group.last.bestCandidateId << "; " << group.scoringTrace.size()
                  << " matching scoring snapshots" << '\n';
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
