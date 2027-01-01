#include "searches/release_search_features.h"
#include "conditions/condition_program.h"
#include "evaluators/checkpoint_time_evaluator.h"
#include "evaluators/distance_target_evaluator.h"
#include "evaluators/scripted_target_evaluator.h"
#include "mutations/random_steering_mutator.h"
#include "mutations/replay_input_script.h"
#include "replay_file_io.h"
#include "searches/cuda_search_configuration.h"
#include "searches/search_runner.h"
#include "time_format.h"

#include <set>
#include <forevervalidator/native.h>

#include <algorithm>
#include <chrono>
#include <optional>
#include <iostream>
#include <stdexcept>

namespace {
using namespace forevertas;
using namespace forevervalidator;
using namespace forevervalidator::experimental;

void Check(bool value, const char *message) {
    if (!value) throw std::runtime_error(message);
}

template<typename Result>
auto Require(Result result) {
    if (!result) throw std::runtime_error(result.Error().diagnostic);
    return std::move(result).Value();
}

bool SameEvent(const PhysicsSandboxAcceptedCheckpointEvent &left,
               const PhysicsSandboxAcceptedCheckpointEvent &right) {
    return left.checkpointSlot == right.checkpointSlot && left.checkpointIndex == right.checkpointIndex &&
            left.lap == right.lap && left.eventIndex == right.eventIndex && left.tick == right.tick &&
            left.timeMs == right.timeMs && left.finish == right.finish;
}

bool SameEvents(const std::vector<PhysicsSandboxAcceptedCheckpointEvent> &left,
                const std::vector<PhysicsSandboxAcceptedCheckpointEvent> &right) {
    return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(), SameEvent);
}

void TestEvaluator() {
    auto settings = DefaultCheckpointTimeOptionSettings();
    auto evaluator = CreateCheckpointTimeEvaluator(settings, 10);
    const auto plan = evaluator->Plan(60000, 5000, 10);
    Check(plan.startTimeMs == 10 && plan.endTimeMs == 60000, "event before mutation boundary was excluded");
    PhysicsSandboxStateView state;
    state.tick = 10;
    state.timeMs = 100;
    state.checkpointsCollected = 1;
    Check(!evaluator->CreateSession()->Observe({}, state), "checkpoint count was mistaken for acceptance");
    state.acceptedCheckpointEvents = {{7, 1, 2, 4, 10, 100, false},
                                      {3, 0, 2, 5, 10, 100, false},
                                      {8, 2, 2, 6, 10, 100, true}};
    Check(!evaluator->CreateSession()->Observe({}, state), "wrong lap matched");
    settings["lap"] = "2";
    settings["checkpointSlot"] = "3";
    settings["eventIndex"] = "5";
    evaluator = CreateCheckpointTimeEvaluator(settings, 10);
    auto session = evaluator->CreateSession();
    const auto sample = session->Observe({}, state);
    Check(sample && sample->score == 100 && sample->timeMs == 100 && session->IsComplete(),
          "simultaneous event selection or canonical timestamp failed");
    Check(sample->description == "Checkpoint 1 of lap 2 (map slot 3, event index 5): " +
                  FormatRaceTimeMilliseconds(100),
          "evaluation description did not name the checkpoint number, map slot and event index");
    Check(!session->Observe({}, state), "accepted event was reported twice");
    Check(evaluator->IsBetter({90, 90, {}}, *sample) && !evaluator->IsBetter({110, 110, {}}, *sample),
          "checkpoint time was not minimized");
    state.timeMs = 110;
    state.tick = 11;
    Check(!evaluator->CreateSession()->Observe({}, state), "stale journal entry leaked into a later tick");
    state.timeMs = 100;
    state.tick = 10;
    settings["eventType"] = "finish";
    settings["checkpointSlot"] = "8";
    settings["eventIndex"] = "6";
    const auto finish = CreateCheckpointTimeEvaluator(settings, 10)->CreateSession()->Observe({}, state);
    Check(finish && finish->description == "Finish of lap 2 (map slot 8, event index 6): " +
                  FormatRaceTimeMilliseconds(100),
          "accepted finish selector failed");
    settings["checkpointSlot"] = "-1";
    settings["eventIndex"] = "18446744073709551615";
    state.acceptedCheckpointEvents.back().eventIndex = UINT64_MAX;
    Check(CreateCheckpointTimeEvaluator(settings, 10)->CreateSession()->Observe({}, state).has_value(),
          "64-bit accepted event identity was rounded");
    for (const auto &[key, value] : std::vector<std::pair<std::string, std::string>>{
            {"checkpointIndex", "0"}, {"lap", "0"}, {"checkpointSlot", "-2"},
            {"eventIndex", "18446744073709551616"}, {"eventType", "position"}}) {
        auto invalid = DefaultCheckpointTimeOptionSettings();
        invalid[key] = value;
        Check(ValidateCheckpointTimeOptionSettings(invalid, 10).has_value(), "invalid checkpoint selector accepted");
    }
    auto gpuSettings = DefaultCheckpointTimeOptionSettings();
    gpuSettings["checkpointIndex"] = "3";
    gpuSettings["lap"] = "2";
    gpuSettings["checkpointSlot"] = "7";
    gpuSettings["eventIndex"] = "18446744073709551615";
    const auto gpu = BuildCudaEvaluator({kCheckpointTimeEvaluationId, gpuSettings}, 10);
    const auto *checkpoint = gpu ? std::get_if<PhysicsSandboxCudaCheckpointEvaluator>(&*gpu) : nullptr;
    Check(checkpoint && !checkpoint->finish && checkpoint->checkpointIndex == 2 && checkpoint->lap == 2 &&
                  checkpoint->checkpointSlot == 7u && checkpoint->eventIndex == UINT64_MAX,
          "checkpoint selectors did not reach the CUDA evaluator exactly");
}

std::vector<PhysicsSandboxAcceptedCheckpointEvent> ReadAcceptedEvents(
        const char *packs, const char *path, SimulationBackend backend,
        const std::vector<ParsedInputCommand> &commands) {
    PhysicsSandboxOptions options;
    options.backend = backend;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = 60000;
    auto sandbox = Require(CreatePhysicsSandbox(Require(OpenInstalledPackDirectory(packs)), options));
    ReplayIdentity identity{path};
    const auto bytes = Require(ReadReplayFileUtf8(path, identity));
    Require(sandbox.LoadReplay({bytes.data(), bytes.size()}, identity));
    const auto baseline = BuildInputScriptBaseline(Require(sandbox.ReadInputs()), commands, 10);
    Check(!baseline.error, "checkpoint fixture input conversion failed");
    Require(sandbox.ReplaceInputs(baseline.events));
    std::vector<PhysicsSandboxAcceptedCheckpointEvent> events;
    bool testedSnapshot = false;
    for (int tick = 0; tick < 6000; ++tick) {
        auto view = Require(sandbox.AdvanceTicks(1));
        for (const auto &event : view.acceptedCheckpointEvents) {
            Check(event.tick == view.tick && event.timeMs == view.timeMs,
                  "accepted event did not use the authoritative simulation tick");
            events.push_back(event);
        }
        if (!testedSnapshot && !view.acceptedCheckpointEvents.empty()) {
            const auto snapshot = Require(sandbox.CaptureState());
            const auto next = Require(sandbox.AdvanceTicks(1));
            Check(next.acceptedCheckpointEvents.empty(), "accepted event persisted into another tick");
            const auto restored = Require(sandbox.RestoreState(snapshot));
            Check(SameEvents(restored.acceptedCheckpointEvents, view.acceptedCheckpointEvents),
                  "sandbox snapshot lost accepted event identity or time");
            testedSnapshot = true;
        }
        if (view.raceCompleted) break;
    }
    Check(testedSnapshot, "replay fixture did not produce accepted events");
    return events;
}

// The Distance target measures the car's collision shapes against each
// trigger: where the race accepts a checkpoint or the finish, the car
// touches that trigger; a second earlier it is clearly away from it.
void TestDistanceToTriggers(const char *packs, const char *path) {
    PhysicsSandboxOptions options;
    options.backend = SimulationBackend::OptimizedCpu;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    options.simulationHorizonMs = 600000;
    auto sandbox = Require(CreatePhysicsSandbox(Require(OpenInstalledPackDirectory(packs)), options));
    ReplayIdentity identity{path};
    const auto bytes = Require(ReadReplayFileUtf8(path, identity));
    Require(sandbox.LoadReplay({bytes.data(), bytes.size()}, identity));
    const auto parsed = ParseInputScript(ExtractReplayInputScript(packs, path));
    Check(!parsed.error, "distance replay script failed to parse");
    const auto baseline = BuildInputScriptBaseline(Require(sandbox.ReadInputs()), parsed.commands, 10);
    Check(!baseline.error, "distance replay input conversion failed");
    Require(sandbox.ReplaceInputs(baseline.events));
    const auto scene = Require(sandbox.ReadScene());
    Check(!scene.checkpointTriggers.empty(), "the map's triggers were not read");
    const auto distanceTo = [&](const PhysicsSandboxAcceptedCheckpointEvent &event,
                                const PhysicsSandboxCarState &car) {
        double best = 1e18;
        for (const auto &trigger : scene.checkpointTriggers) {
            const bool finishLine = trigger.role != PhysicsSandboxCheckpointTriggerRole::Checkpoint;
            if (event.finish ? finishLine
                             : !finishLine && trigger.checkpointSlot == event.checkpointSlot) {
                best = std::min(best, CarDistanceToTriangles(scene.carEllipsoids, trigger.triangles, car));
            }
        }
        return best;
    };
    // Selectors as the Checkpoint time target: the second checkpoint of lap
    // 1, any slot, is reached exactly when the run takes its second one.
    auto second = CreateDistanceTargetEvaluator(
            {{"minTimeMs", "0"}, {"maxTimeMs", "600000"}, {"eventType", "checkpoint"},
             {"checkpointIndex", "2"}, {"lap", "1"}, {"checkpointSlot", "-1"},
             {"eventIndex", "0"}, {"route", "straight"}, {"reach", "32"}}, 10);
    second->BindScene(sandbox);
    auto secondSession = second->CreateSession();
    std::optional<double> secondReachedMs;
    std::uint64_t secondEventMs = 0u;
    std::size_t checkpointEvents = 0u;
    const auto initial = Require(sandbox.CaptureState());
    std::set<std::uint32_t> missing;
    for (int tick = 0; tick < 60000 && !secondReachedMs; ++tick) {
        const auto view = Require(sandbox.AdvanceTicks(1));
        for (const auto &event : view.acceptedCheckpointEvents) {
            if (!event.finish && ++checkpointEvents == 2u) secondEventMs = event.timeMs;
        }
        if (const auto sample = secondSession->Observe(std::nullopt, view);
            sample && sample->score < 1e12) {
            secondReachedMs = sample->timeMs;
        } else if (sample) {
            // not there yet: first one checkpoint is missing before it, then none
            const auto miss = DistanceTargetMissOf(sample->score);
            Check(miss && miss->before == (checkpointEvents == 0u ? 1u : 0u) && miss->metres > -1.0 && miss->metres < 1e5,
                  "the distance score miscounts the checkpoints still to take");
            const std::string text = sample->description;
            Check((text.find("(1 checkpoint before it)") != std::string::npos) == (miss->before == 1u),
                  "the distance's description miscounts the checkpoints still to take");
            missing.insert(miss->before);
        }
        if (view.raceCompleted) break;
    }
    Check(secondReachedMs && secondEventMs != 0u &&
                  *secondReachedMs == static_cast<double>(secondEventMs),
          "the distance target did not reach the second checkpoint when the run took it");
    Check(missing == std::set<std::uint32_t>{0u, 1u}, "the run was not told nearer after its first checkpoint");
    Check(!DistanceTargetMissOf(13640.0) && DistanceTargetMissOf(1e12 + 3e6 - 0.01)->before == 3u &&
                  std::abs(DistanceTargetMissOf(1e12 + 3e6 - 0.01)->metres + 0.01) < 1e-3,
          "a distance score is not split into what it is made of");
    Require(sandbox.RestoreState(initial));
    std::vector<PhysicsSandboxCarState> history;
    const auto carTriggerGeometry = CarTriggerDistances::Prepare(scene);
    std::optional<PhysicsSandboxStateView> oneTickEarlier;
    std::uint64_t finishTickMs = 0u;
    std::size_t checked = 0u;
    for (int tick = 0; tick < 60000; ++tick) {
        auto view = Require(sandbox.AdvanceTicks(1));
        history.push_back(view.car);
        for (const auto &event : view.acceptedCheckpointEvents) {
            const double touching = distanceTo(event, view.car);
            const double before = history.size() > 100u
                    ? distanceTo(event, history[history.size() - 101u])
                    : 1e18;
            std::cerr << (event.finish ? "finish" : "checkpoint slot ")
                      << (event.finish ? std::string() : std::to_string(event.checkpointSlot))
                      << " at " << event.timeMs << " ms: " << touching
                      << " m (1 s before: " << before << " m)\n";
            Check(touching <= 0.05, "the car was away from the trigger it passed");
            Check(before > 1.0, "the car was already at a trigger a second before passing it");
            const int slot = event.finish ? CarTriggerDistances::kFinish : static_cast<int>(event.checkpointSlot);
            auto expr = CompileScalarExpression(event.finish ? "distance(car, finish)"
                    : "distance(car, checkpoint(" + std::to_string(event.checkpointSlot) + "))");
            Check(expr.program.has_value(), "native trigger-distance expression did not compile");
            expr.program->BindCarTriggerDistances(carTriggerGeometry);
            const auto exprGap = expr.program->Evaluate(view, view, {});
            Check(exprGap == carTriggerGeometry->Measure(slot, view),
                  "the expression did not use the exact event's physical map slot");
            const auto previousGap = oneTickEarlier ? carTriggerGeometry->Measure(slot, *oneTickEarlier)
                                                     : std::nullopt;
            const double closest = std::min(exprGap.value_or(1e18), previousGap.value_or(1e18));
            std::cerr << "scored pose gap around " << event.timeMs << " ms: " << closest << " m\n";
            Check(closest < 0.4, "the two exact tick poses straddle an event but are away from its trigger");
            if (event.finish) finishTickMs = event.timeMs;
            ++checked;
        }
        if (view.raceCompleted) break;
        oneTickEarlier = std::move(view);
    }
    Check(checked != 0u && finishTickMs >= 1000u, "the replay passed no trigger or no finish");
    if (release_search::kCarTriggerDistance) {
        SearchRequest expressionSearch{packs,path};
        expressionSearch.simulationHorizonMs = static_cast<std::uint32_t>(finishTickMs);
        expressionSearch.baseInputCommands = parsed.commands;
        expressionSearch.evaluationTarget = {kScriptedTargetEvaluationId, DefaultScriptedTargetOptionSettings()};
        expressionSearch.evaluationTarget.settings["script"] = "min distance(car, finish)";
        expressionSearch.evaluationTarget.settings["minTimeMs"] = std::to_string(finishTickMs - 1000u);
        expressionSearch.evaluationTarget.settings["maxTimeMs"] = std::to_string(finishTickMs);
        expressionSearch.condition = CompileConditionScript("distance(car, finish) < 0.05").program;
        const auto scored = EvaluateBaseline(expressionSearch);
        Check(scored && scored->bestScore >= -0.05 && scored->bestScore <= 0.0 &&
              scored->bestEvaluationTimeMs >= finishTickMs - 1000u,
              "native Custom + Condition did not agree near the actual finish");
        const auto preview = PreviewAttempts(expressionSearch, 0u);
        Check(preview.base.sample && preview.base.sample->score == scored->bestScore &&
              preview.base.sample->timeMs == scored->bestEvaluationTimeMs,
              "preview and native search did not share the same collision geometry");
        expressionSearch.condition = CompileConditionScript("distance(car, checkpoint(1023)) < 0.1").program;
        bool refused = false;
        try {
            static_cast<void>(EvaluateBaseline(expressionSearch));
        } catch (const std::invalid_argument &error) {
            refused = std::string(error.what()).find("checkpoint(1023)") != std::string::npos;
        }
        Check(refused, "native search must refuse an unknown physical slot");
        std::cerr << "bound Custom + Condition + Preview agree at " << scored->bestEvaluationTimeMs
                  << " ms, gap " << -scored->bestScore << " m; missing slot refused\n";
    }
    // What one tick of the Distance target costs, over the whole run.
    auto evaluator = CreateDistanceTargetEvaluator(
            {{"minTimeMs", "0"}, {"maxTimeMs", "600000"}, {"eventType", "finish"},
             {"checkpointIndex", "1"}, {"lap", "1"}, {"checkpointSlot", "-1"},
             {"eventIndex", "0"}, {"route", "straight"}, {"reach", "32"}}, 10);
    evaluator->BindScene(sandbox);
    auto session = evaluator->CreateSession();
    PhysicsSandboxStateView state;
    const auto start = std::chrono::steady_clock::now();
    double sink = 0.0;
    for (const auto &car : history) {
        state.car = car;
        if (const auto sample = session->Observe(std::nullopt, state)) sink += sample->score;
    }
    const double ns = std::chrono::duration<double, std::nano>(
            std::chrono::steady_clock::now() - start).count();
    std::cerr << "distance target: " << ns / static_cast<double>(history.size())
              << " ns per tick over " << history.size() << " ticks (" << (sink > 0.0) << ")\n";
}

#if FOREVERVALIDATOR_HAS_CUDA || FOREVERVALIDATOR_HAS_HIP
// The CUDA/HIP kernel names each accepted event from the race counters. Every
// event of the run, selected several ways, must be reported at the CPU
// journal's tick (or not at all for a selector that names no event). The CPU
// runs up to shortly before each event so each GPU launch stays short enough
// for a display GPU's watchdog.
void TestGpuEvents(SimulationBackend backend, const char *packs, const char *path,
                    const std::vector<ParsedInputCommand> &commands,
                    const std::vector<PhysicsSandboxAcceptedCheckpointEvent> &reference,
                    bool focused = false) {
    PhysicsSandboxOptions options;
    options.backend = backend;
    options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
    // A run just past the last event keeps the GPU allocation small.
    options.simulationHorizonMs = static_cast<std::uint32_t>(reference.back().timeMs / 10 * 10 + 1000);
    auto sandbox = Require(CreatePhysicsSandbox(Require(OpenInstalledPackDirectory(packs)), options));
    ReplayIdentity identity{path};
    const auto bytes = Require(ReadReplayFileUtf8(path, identity));
    Require(sandbox.LoadReplay({bytes.data(), bytes.size()}, identity));
    const auto baseline = BuildInputScriptBaseline(Require(sandbox.ReadInputs()), commands, 10);
    Check(!baseline.error, "CUDA checkpoint fixture input conversion failed");
    Require(sandbox.ReplaceInputs(baseline.events));
    const auto initial = Require(sandbox.CaptureState());
    std::size_t compared = 0;
    for (const auto &event : reference) {
        // The GPU branch starts one tick after the sandbox's current time.
        const std::int64_t branch = (static_cast<std::int64_t>(event.timeMs) - 200) / 10 * 10;
        Require(sandbox.RestoreState(initial));
        Require(sandbox.AdvanceTicks(static_cast<std::uint32_t>((branch - 10) / 10)));
        for (int selector = 0; selector < 5; ++selector) {
            if (focused && selector != 0 && selector != 3 && selector != 4) continue;
            PhysicsSandboxCudaCheckpointEvaluator evaluator;
            evaluator.finish = event.finish;
            evaluator.checkpointIndex = event.checkpointIndex;
            evaluator.lap = static_cast<std::uint32_t>(event.lap);
            if (selector == 1 || selector == 3) evaluator.checkpointSlot = event.checkpointSlot;
            if (selector == 2 || selector == 3) evaluator.eventIndex = event.eventIndex;
            if (selector == 4) evaluator.checkpointSlot = event.checkpointSlot + 1u;
            PhysicsSandboxCudaSearchConfiguration configuration;
            configuration.maximumBatchSize = 4;
            configuration.earliestMutationTimeMs = branch;
            configuration.evaluationStartTimeMs = branch;
            configuration.evaluationEndTimeMs = static_cast<std::int64_t>(event.timeMs) + 100;
            // Mutations come after the event, so every candidate reaches it
            // at the same tick as the base inputs.
            PhysicsSandboxCudaRandomSteeringModifier steering;
            steering.window = {static_cast<std::int64_t>(event.timeMs) + 50,
                               static_cast<std::int64_t>(event.timeMs) + 50, 7u};
            configuration.modifiers = {steering};
            configuration.evaluator = evaluator;
            auto session = Require(CreatePhysicsSandboxCudaSearchSession(sandbox, configuration));
            const auto base = Require(session.EvaluateBaseline());
            const auto batch = Require(session.RunBatch(0, 4));
            const bool expected = selector != 4;
            Check(base.bestValid == expected && (!expected || base.bestScore == event.timeMs),
                  "CUDA baseline named a different accepted checkpoint event than the CPU journal");
            Check(!batch.bestChanged || !batch.bestIsMutation,
                  "a CUDA candidate reached the same accepted event earlier than possible");
            ++compared;
        }
    }
    std::cout << (backend == SimulationBackend::Hip ? "hip: " : "cuda: ")
              << compared << " checkpoint selections match the CPU journal\n";
}
#endif

void TestReplayAndSearch(const char *packs, const char *path) {
    auto parsed = ParseInputScript(ExtractReplayInputScript(packs, path));
    Check(!parsed.error, "checkpoint replay script failed to parse");
    const auto reference = ReadAcceptedEvents(packs, path, SimulationBackend::Reference, parsed.commands);
    const auto optimized = ReadAcceptedEvents(packs, path, SimulationBackend::OptimizedCpu, parsed.commands);
    Check(SameEvents(reference, optimized), "CPU backends disagree on accepted checkpoint identity/time");
    const auto finish = std::find_if(reference.begin(), reference.end(), [](const auto &event) { return event.finish; });
    Check(finish != reference.end(), "fixture has no accepted finish event");
    SearchRequest request(packs, path);
    const auto lateTime = finish->timeMs + 100;
    request.simulationHorizonMs = static_cast<std::uint32_t>(lateTime + 100);
    request.baseInputCommands = parsed.commands;
    ParsedInputCommand later;
    later.userTimeMs = static_cast<std::int64_t>(lateTime);
    later.action = SandboxInputAction::Steer;
    later.value.kind = PhysicsSandboxInputValueKind::Analog;
    later.value.analog = 0;
    request.baseInputCommands.push_back(later);
    auto modifier = DefaultRandomSteeringOptionSettings();
    modifier["minTimeMs"] = modifier["maxTimeMs"] = std::to_string(lateTime);
    request.modifiers = {{kRandomSteeringModifierId, modifier}};
    auto target = DefaultCheckpointTimeOptionSettings();
    target["eventType"] = "finish";
    target["lap"] = std::to_string(finish->lap);
    target["checkpointSlot"] = std::to_string(finish->checkpointSlot);
    target["eventIndex"] = std::to_string(finish->eventIndex);
    request.evaluationTarget = {kCheckpointTimeEvaluationId, target};
    // Completed laps rise on the finish tick itself, so this holds exactly
    // from the selected event onward and its negation rejects that tick.
    request.condition = CompileConditionScript("car.completed_laps >= " + std::to_string(finish->lap)).program;
    SearchRunControl control;
    control.sampleBestTimeline = false;
    control.iterationLimit = 4;
    for (const auto backend : {PhysicsBackend::Reference, PhysicsBackend::OptimizedCpu,
                               PhysicsBackend::MultiThreadedCpu}) {
        request.backend = backend;
        request.parallelSampleCount = backend == PhysicsBackend::MultiThreadedCpu ? 2 : 1;
        const auto result = RunSearch(request, &control);
        Check(result.bestScore == finish->timeMs && result.bestState.timeMs == finish->timeMs &&
              result.iterations == 4, "checkpoint search missed an eligible event before its mutation window");
        std::cout << PhysicsBackendId(backend) << ": accepted event " << finish->eventIndex
                  << " at " << finish->timeMs << " ms, 4 mutation attempts\n";
    }
    request.backend = PhysicsBackend::OptimizedCpu;
    control.iterationLimit = 0;
    const auto expectNoEvent = [&]() {
        bool missing = false;
        try { RunSearch(request, &control); }
        catch (const std::runtime_error &error) {
            if (std::string(error.what()) != "no iteration satisfied the selected evaluation target") throw;
            missing = true;
        }
        Check(missing, "missing or condition-rejected checkpoint was reported later");
    };
    request.condition = CompileConditionScript("car.completed_laps < " + std::to_string(finish->lap)).program;
    expectNoEvent();
    request.condition = CompileConditionScript("").program;
    request.evaluationTarget.settings["eventIndex"] = std::to_string(finish->eventIndex + 1);
    expectNoEvent();
#if FOREVERVALIDATOR_HAS_CUDA
    if (QueryCudaBackendDiagnostics().IsReady())
        TestGpuEvents(SimulationBackend::Cuda, packs, path, parsed.commands, reference);
#endif
#if FOREVERVALIDATOR_HAS_HIP
    if (QueryHipBackendDiagnostics().IsReady())
        TestGpuEvents(SimulationBackend::Hip, packs, path, parsed.commands, reference);
#endif
}
}  // namespace

int main(int argc, char **argv) {
    const bool hipTargetsOnly = argc == 4 && std::string(argv[3]) == "--hip-targets-only";
    if (argc != 3 && !hipTargetsOnly) return 2;
    try {
        TestEvaluator();
        if (hipTargetsOnly) {
#if FOREVERVALIDATOR_HAS_HIP
            Check(QueryHipBackendDiagnostics().IsReady(), "HIP target smoke requires a ready HIP device");
            const auto parsed = ParseInputScript(ExtractReplayInputScript(argv[1], argv[2]));
            Check(!parsed.error, "checkpoint replay script failed to parse");
            const auto reference = ReadAcceptedEvents(
                    argv[1], argv[2], SimulationBackend::OptimizedCpu, parsed.commands);
            const auto checkpoint = std::find_if(reference.begin(), reference.end(),
                                                [](const auto &event) { return !event.finish; });
            const auto finish = std::find_if(reference.begin(), reference.end(),
                                            [](const auto &event) { return event.finish; });
            Check(checkpoint != reference.end() && finish != reference.end(),
                  "HIP checkpoint smoke requires one checkpoint and one finish");
            TestGpuEvents(SimulationBackend::Hip, argv[1], argv[2], parsed.commands,
                          {*checkpoint, *finish}, true);
            return 0;
#else
            throw std::runtime_error("HIP target smoke requires a HIP build");
#endif
        }
        TestDistanceToTriggers(argv[1], argv[2]);
        TestReplayAndSearch(argv[1], argv[2]);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
