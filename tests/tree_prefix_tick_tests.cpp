#include "mutations/input_event_formatter.h"
#include "replay_file_io.h"
#include "searches/tree_search.h"

#include <forevervalidator/native.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace forevertas;
using namespace forevervalidator;
using namespace forevervalidator::experimental;

constexpr std::uint32_t kTick = 10u;
constexpr std::uint32_t kHorizon = 2000u;
constexpr std::int64_t kObserve = 1800;
constexpr MutationTimeRange kSegment{500, 1600};

void Check(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}

template <typename Result>
auto Take(Result result) {
    if (!result) throw std::runtime_error(result.Error().diagnostic);
    return std::move(result).Value();
}

struct Fixture {
    const char *packs;
    const char *path;
    SimulationBackend backend;

    PhysicsSandbox Open() const {
        PhysicsSandboxOptions options;
        options.backend = backend;
        options.timelineMode = PhysicsSandboxTimelineMode::Canonical;
        options.tickDurationMs = kTick;
        options.simulationHorizonMs = kHorizon;
        auto sandbox = Take(CreatePhysicsSandbox(Take(OpenInstalledPackDirectory(packs)), options));
        const ReplayIdentity identity{path};
        const auto bytes = Take(ReadReplayFileUtf8(path, identity));
        Take(sandbox.LoadScenario({bytes.data(), bytes.size()}, identity));
        return sandbox;
    }

    PhysicsSandboxStateView Evaluate(const std::vector<SandboxInputEvent> &events) const {
        auto sandbox = Open();
        Take(sandbox.ReplaceInputs(events));
        return Take(sandbox.AdvanceTicks(static_cast<std::uint32_t>(kObserve) / kTick));
    }
};

SandboxInputEvent Brake(std::int32_t time, bool pressed) {
    using namespace forevervalidator::experimental;
    return {time, SandboxInputAction::Brake,
            {PhysicsSandboxInputValueKind::Switch,
             pressed ? PhysicsSandboxSwitchState::Pressed : PhysicsSandboxSwitchState::Released,
             0}};
}

class TwoBrakeRemovals final : public InputMutator {
public:
    explicit TwoBrakeRemovals(std::array<std::int32_t, 2> times) : times_(times) {}

    MutationResult Mutate(const MutationRequest &request) const override {
        if (request.anchors != nullptr) {
            RecordMutationAnchor(request, times_.front());
            return {};
        }
        Check(request.segment != nullptr, "expected a real tree segment");
        const auto remove = Brake(times_[next_++ % times_.size()], true);
        MutationWindowPatch patch{kSegment.minimumTimeMs, kSegment.maximumTimeMs, {}};
        for (const auto &event : request.baselineInputs) {
            if (event.timeMs >= patch.minimumTimeMs && event.timeMs <= patch.maximumTimeMs &&
                !SameInputEvent(event, remove)) patch.events.push_back(event);
        }
        return {{}, 1u, std::move(patch)};
    }

    std::int64_t EarliestMutationTimeMs() const override { return kSegment.minimumTimeMs; }
    MutationTimeRange AffectedTimeRange() const override { return kSegment; }

private:
    std::array<std::int32_t, 2> times_;
    mutable std::size_t next_ = 0u;
};

class TickProbeSession final : public IterationEvaluationSession {
public:
    std::unique_ptr<IterationEvaluationSession> Clone() const override {
        return std::make_unique<TickProbeSession>(*this);
    }
    std::optional<EvaluationSample> Observe(const std::optional<PhysicsSandboxStateView> &,
                                            const PhysicsSandboxStateView &state) override {
        const double x = state.car.linearSpeed.x, y = state.car.linearSpeed.y, z = state.car.linearSpeed.z;
        return EvaluationSample{x * x + y * y + z * z,
                                static_cast<double>(state.timeMs), "squared speed"};
    }
};

class TickProbeEvaluator final : public IterationEvaluator {
public:
    EvaluationPlan Plan(std::int64_t, std::int64_t, std::uint32_t) const override {
        return {kObserve, kObserve};
    }
    std::unique_ptr<IterationEvaluationSession> CreateSession() const override {
        return std::make_unique<TickProbeSession>();
    }
    bool IsBetter(const EvaluationSample &a, const EvaluationSample &b) const override {
        return a.score > b.score;
    }
    // Ask the tree for a result for each leaf, not just live incumbents.
    bool CompareAtEndOnly() const override { return true; }
};

bool SameVector(const Vector3 &a, const Vector3 &b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

void Run(const Fixture &fixture, int offset) {
    auto sandbox = fixture.Open();
    auto script = ParseInputScript("0.00 press up");
    Check(static_cast<bool>(script), "fixture script did not parse");
    auto baseline = BuildInputScriptBaseline(Take(sandbox.ReadInputs()), script.commands, kTick);
    Check(static_cast<bool>(baseline), "fixture inputs did not build");
    const std::array<std::int32_t, 2> times{1100 + offset, 1300 + offset};
    for (const auto time : times) {
        baseline.events.push_back(Brake(time, true));
        baseline.events.push_back(Brake(time - offset + 80, false));
    }
    std::stable_sort(baseline.events.begin(), baseline.events.end(), [](const auto &a, const auto &b) {
        return a.timeMs < b.timeMs;
    });
    Take(sandbox.ReplaceInputs(baseline.events));
    const auto inputs = Take(sandbox.ReadInputs());
    TickProbeEvaluator evaluator;
    TwoBrakeRemovals mutator(times);
    TreeSearchSettings settings;
    settings.segmentCount = 1u;
    settings.leafCount = 2u;
    std::vector<SearchLiveUpdate> leaves;
    SearchRunControl bound;
    bound.iterationLimit = 2u;
    bound.sampleBestTimeline = false;
    bound.sampleImprovementTimelines = false;
    bound.attemptCompleted = [&](auto index, auto result) {
        if (index && result) leaves.push_back(std::move(*result));
    };
    SearchExecutionContext context{sandbox, kTick, mutator, evaluator, &bound};
    context.simulationHorizonMs = kHorizon;
    const auto result = TreeSearch(settings).Run(context);
    Check(result.iterations == 2u && leaves.size() == times.size(),
          "expected two scored leaves on the shared tree prefix");
    for (std::size_t i = 0u; i < leaves.size(); ++i) {
        auto expectedInputs = inputs;
        const auto remove = Brake(times[i], true);
        expectedInputs.erase(std::remove_if(expectedInputs.begin(), expectedInputs.end(),
                [&](const auto &event) { return SameInputEvent(event, remove); }), expectedInputs.end());
        const auto &attempt = leaves[i];
        Check(expectedInputs.size() + 1u == inputs.size() &&
              expectedInputs.size() == attempt.bestInputs.size() &&
              std::equal(expectedInputs.begin(), expectedInputs.end(), attempt.bestInputs.begin(), SameInputEvent),
              "resuming a sibling dropped or altered an input outside its own patch");
        // Fresh replay, no shared snapshots, one AdvanceTicks from the root.
        const auto expected = fixture.Evaluate(expectedInputs);
        const auto &actual = attempt.bestState;
        const auto expectedScore = evaluator.CreateSession()->Observe(std::nullopt, expected);
        Check(expectedScore.has_value() && expectedScore->score == attempt.bestScore &&
              expected.timeMs == actual.timeMs && expected.timeMs == kObserve &&
              SameVector(expected.car.position, actual.car.position) &&
              SameVector(expected.car.linearSpeed, actual.car.linearSpeed) &&
              SameVector(expected.car.angularSpeed, actual.car.angularSpeed) &&
              expected.car.rotationX == actual.car.rotationX &&
              expected.car.rotationY == actual.car.rotationY &&
              expected.car.rotationZ == actual.car.rotationZ &&
              expected.car.rotationW == actual.car.rotationW,
              "tree leaf physics or score differs from an independent replay");
    }
    std::printf("Tree siblings match independent full replay: backend=%d offset=%d ms\n",
                static_cast<int>(fixture.backend), offset);
}
}  // namespace

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    try {
        for (auto backend : {SimulationBackend::Reference, SimulationBackend::OptimizedCpu}) {
            for (const int offset : {0, 1, 3, 9}) Run({argv[1], argv[2], backend}, offset);
        }
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
