#ifndef FOREVERTAS_TESTS_ANTI_TRIGGER_SEARCH_CASES_H
#define FOREVERTAS_TESTS_ANTI_TRIGGER_SEARCH_CASES_H

// A real search with an anti-trigger put on the way of its best run (the base
// run or an attempt): a box, then a concave shape, that another run passes by.
// Every engine has to reject the same runs as the Reference CPU, and so find
// the same next best one.

#include "conditions/anti_trigger_rules.h"
#include "conditions/condition_program.h"
#include "mutations/replay_input_script.h"
#include "physics_backend.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace forevertas_tests {

using Step = std::array<float, 3>;

// How near a run's way comes to a point.
inline double DistanceToWay(const std::vector<Step> &way, const Step &point) {
    double nearest = std::numeric_limits<double>::infinity();
    for (std::size_t i = 1u; i < way.size(); ++i) {
        double along = 0.0, length = 0.0;
        for (std::size_t axis = 0u; axis < 3u; ++axis) {
            const double step = static_cast<double>(way[i][axis]) - way[i - 1u][axis];
            along += (static_cast<double>(point[axis]) - way[i - 1u][axis]) * step;
            length += step * step;
        }
        const double t = length > 0.0 ? std::clamp(along / length, 0.0, 1.0) : 0.0;
        double square = 0.0;
        for (std::size_t axis = 0u; axis < 3u; ++axis) {
            const double at = way[i - 1u][axis] + t * (static_cast<double>(way[i][axis]) - way[i - 1u][axis]);
            square += (point[axis] - at) * (point[axis] - at);
        }
        nearest = std::min(nearest, std::sqrt(square));
    }
    return nearest;
}

// The search, its best run without anti-triggers, and a box and a concave
// shape (both named "Gate") on that run's way, which another run passes by.
struct AntiTriggerCase {
    forevertas::SearchRequest request;
    forevertas::SearchResult open;
    std::vector<forevertas::ConditionTrigger> triggers;
    double room = 0.0;
};

inline constexpr std::uint64_t kAntiTriggerAttempts = 32u;

inline forevertas::SearchResult RunAntiTriggerSearch(const forevertas::SearchRequest &request, forevertas::PhysicsBackend on,
                                                     std::uint32_t batch) {
    using namespace forevertas;
    SearchRequest search = request;
    search.backend = on;
    search.parallelSampleCount = batch;
    SearchRunControl control;
    control.iterationLimit = kAntiTriggerAttempts;
    control.reuseLoadedSandbox = true;
    return RunSearch(search, &control);
}

inline AntiTriggerCase MakeAntiTriggerCase(const char *packs, const char *replay) {
    using namespace forevertas;
    static constexpr std::uint64_t kAttempts = kAntiTriggerAttempts;
    SearchRequest request{packs, replay};
    const auto parsed = ParseInputScript(ExtractReplayInputScript(packs, replay));
    if (!parsed) throw std::runtime_error(*parsed.error);
    request.baseInputCommands = parsed.commands;
    request.simulationHorizonMs = 1600u;
    request.searchAlgorithm.settings["autoPromoteBest"] = "false";
    const auto *const steering = FindModifier(kRandomSteeringModifierId);
    const auto *const velocity = FindEvaluationTarget(kVelocityEvaluationId);
    if (steering == nullptr || velocity == nullptr) throw std::runtime_error("missing anti-trigger search options");
    request.modifiers = {{steering->id, steering->defaultSettings}};
    request.modifiers.front().settings["minTimeMs"] = "0";
    request.modifiers.front().settings["maxTimeMs"] = "900";
    request.evaluationTarget = {velocity->id, velocity->defaultSettings};
    request.evaluationTarget.settings["minTimeMs"] = "1000";
    request.evaluationTarget.settings["maxTimeMs"] = "1000";
    request.backend = PhysicsBackend::Reference;
    request.parallelSampleCount = 1u;
    const SearchResult open = RunAntiTriggerSearch(request, PhysicsBackend::Reference, 1u);
    const AttemptsPreview preview = PreviewAttempts(request, kAttempts);
    if (preview.attempts.empty()) throw std::runtime_error("the search made no attempt");
    // the place on the best run's way that is the farthest from the other's
    const std::vector<Step> &attempt = preview.attempts.front().positions;
    const std::vector<Step> &best = open.winningIterationIndex ? attempt : preview.base.positions;
    const std::vector<Step> &other = open.winningIterationIndex ? preview.base.positions : attempt;
    Step place{};
    double room = 0.0;
    for (std::size_t i = 20u; i < best.size() && i < 150u; ++i) {
        const double distance = DistanceToWay(other, best[i]);
        if (distance <= room) continue;
        room = distance;
        place = best[i];
    }
    if (room < 0.01) throw std::runtime_error("the best run never leaves the other's way");

    ConditionTrigger box;
    box.name = "Gate";
    box.x = place[0];
    box.y = place[1];
    box.z = place[2];
    box.sizeX = box.sizeY = box.sizeZ = room;
    ConditionTrigger arrow;   // concave, lying flat, the place inside it
    arrow.kind = ConditionTrigger::Kind::Shape;
    arrow.name = "Gate";
    arrow.plane = 1;
    arrow.x = place[0];
    arrow.y = place[1] - room * 0.3;
    arrow.z = place[2];
    arrow.depth = room * 0.6;
    const double size = room * 0.7;
    arrow.polygon = {{0.0, size}, {-0.8 * size, -0.6 * size}, {0.0, -0.3 * size}, {0.8 * size, -0.6 * size}};
    return {std::move(request), open, {box, arrow}, room};
}

// The search with one anti-trigger on the box or on the shape, for its whole run.
inline forevertas::SearchRequest AntiTriggerSearch(const AntiTriggerCase &found, bool shape) {
    using namespace forevertas;
    AntiTriggerRule rule;
    rule.trigger = "Gate";
    rule.toMs = 1600;
    const ConditionTrigger &trigger = found.triggers[shape ? 1u : 0u];
    const auto compiled = CompileConditionScript(WriteAntiTriggerRule(rule), {}, {trigger});
    if (!compiled.program) throw std::runtime_error(compiled.error.value_or("no anti-trigger condition"));
    SearchRequest request = found.request;
    request.condition = compiled.program;
    return request;
}

inline bool CheckAntiTriggerSearches(const char *packs, const char *replay, forevertas::PhysicsBackend backend,
                                     std::uint32_t batchSize) {
    using namespace forevertas;
    const AntiTriggerCase found = MakeAntiTriggerCase(packs, replay);
    const SearchResult &open = found.open;
    const double room = found.room;
    bool okay = true;
    for (const bool shape : {false, true}) {
        const std::string name = shape ? "shape" : "box";
        const SearchRequest request = AntiTriggerSearch(found, shape);
        const SearchResult reference = RunAntiTriggerSearch(request, PhysicsBackend::Reference, 1u);
        std::cout << "anti-trigger " << name << " (" << room << " m): best " << reference.bestScore << ", without it "
                  << open.bestScore << std::endl;
        if (reference.winningIterationIndex == open.winningIterationIndex || !(reference.bestScore < open.bestScore)) {
            std::cerr << "anti-trigger " << name << ": the run through it was not rejected\n";
            okay = false;
        }
        const SearchResult exact = RunAntiTriggerSearch(request, backend, batchSize);
        if (exact.bestScore != reference.bestScore || exact.winningIterationIndex != reference.winningIterationIndex ||
            exact.bestEvaluationTimeMs != reference.bestEvaluationTimeMs) {
            std::cerr << "anti-trigger " << name << ": exact search found " << exact.bestScore << ", the Reference CPU "
                      << reference.bestScore << '\n';
            okay = false;
        }
    }
    return okay;
}

}  // namespace forevertas_tests

#endif  // FOREVERTAS_TESTS_ANTI_TRIGGER_SEARCH_CASES_H
