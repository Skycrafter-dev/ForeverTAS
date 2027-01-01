#include "anti_trigger_search_cases.h"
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
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using forevertas::ConditionTrigger;
using forevervalidator::experimental::PhysicsSandboxStateView;
using Point = std::array<float, 3>;

void Check(bool okay, const char *why) {
    if (!okay) throw std::runtime_error(why);
}

PhysicsSandboxStateView Tick(Point point, std::uint32_t time = 20u) {
    PhysicsSandboxStateView view{};
    view.timeMs = time;
    view.car.position = {point[0], point[1], point[2]};
    return view;
}

// Independent slab-interval oracle, not the condition emitter's tests.
bool Intersects(const ConditionTrigger &box, Point p, Point q) {
    const std::array<long double, 3> center{box.x, box.y, box.z};
    const std::array<long double, 3> width{box.sizeX, box.sizeY, box.sizeZ};
    long double first = 0.0L;
    long double last = 1.0L;
    for (std::size_t axis = 0; axis < 3u; ++axis) {
        const long double low = center[axis] - width[axis] / 2.0L;
        const long double high = center[axis] + width[axis] / 2.0L;
        const long double delta = static_cast<long double>(q[axis]) - p[axis];
        if (delta == 0.0L) {
            if (p[axis] < low || p[axis] > high) return false;
            continue;
        }
        const long double a = (low - p[axis]) / delta;
        const long double b = (high - p[axis]) / delta;
        first = std::max(first, std::min(a, b));
        last = std::min(last, std::max(a, b));
        if (first > last) return false;
    }
    return true;
}
// A shape in halves of a metre, with whole numbers only: its convex pieces,
// each counterclockwise in the plane, and its depth. Exact, and another way
// than the conditions' instructions.
using Corner = std::pair<int, int>;
struct WholeShape {
    std::vector<Corner> outline;
    std::vector<std::vector<Corner>> pieces;
    int depth = 0;
};
using WholePoint = std::array<int, 3>;   // along the plane's two axes, then its normal

bool Touches(const WholeShape &shape, const WholePoint &p, const WholePoint &q) {
    for (const auto &piece : shape.pieces) {
        // the part of the step inside, as fractions first/firstOf .. last/lastOf
        long long first = 0, firstOf = 1, last = 1, lastOf = 1;
        bool possible = true;
        const auto side = [&](long long a, long long c) {   // 0 or more inside, at the step's start and end
            if (a < 0 && c < 0) possible = false;
            if (a < 0 && c >= 0 && -a * firstOf > first * (c - a)) { first = -a; firstOf = c - a; }
            if (a >= 0 && c < 0 && a * lastOf < last * (a - c)) { last = a; lastOf = a - c; }
        };
        side(p[2], q[2]);
        side(shape.depth - p[2], shape.depth - q[2]);
        for (std::size_t i = 0u; i < piece.size(); ++i) {
            const Corner a = piece[i], b = piece[(i + 1u) % piece.size()];
            const auto left = [&](const WholePoint &x) {
                return static_cast<long long>(b.first - a.first) * (x[1] - a.second) -
                       static_cast<long long>(b.second - a.second) * (x[0] - a.first);
            };
            side(left(p), left(q));
        }
        if (possible && first * lastOf <= last * firstOf) return true;
    }
    return false;
}

void TestShapes() {
    using namespace forevertas;
    const std::vector<WholeShape> shapes{
            {{{-4, -4}, {4, -4}, {4, 4}, {-4, 4}}, {{{-4, -4}, {4, -4}, {4, 4}, {-4, 4}}}, 4},
            {{{0, 0}, {6, 1}, {2, 7}}, {{{0, 0}, {6, 1}, {2, 7}}}, 3},
            // an L, drawn clockwise
            {{{-6, 6}, {0, 6}, {0, 0}, {6, 0}, {6, -6}, {-6, -6}},
             {{{-6, -6}, {6, -6}, {6, 0}, {-6, 0}}, {{-6, 0}, {0, 0}, {0, 6}, {-6, 6}}}, 5},
            // a U: a step may go through its opening
            {{{-6, -6}, {6, -6}, {6, 6}, {3, 6}, {3, -3}, {-3, -3}, {-3, 6}, {-6, 6}},
             {{{-6, -6}, {6, -6}, {6, -3}, {-6, -3}}, {{-6, -3}, {-3, -3}, {-3, 6}, {-6, 6}},
              {{3, -3}, {6, -3}, {6, 6}, {3, 6}}}, 2},
            // an arrowhead, no side along an axis
            {{{0, 8}, {-7, -5}, {0, -1}, {7, -5}}, {{{0, 8}, {-7, -5}, {0, -1}}, {{0, 8}, {0, -1}, {7, -5}}}, 6},
    };
    std::mt19937 random(1802);
    std::uniform_int_distribution<int> place(-12, 12);
    int hits = 0, misses = 0;
    for (const WholeShape &whole : shapes) {
        for (int plane = 0; plane < 3; ++plane) {
            const std::array<std::size_t, 3> axes = plane == 0 ? std::array<std::size_t, 3>{0u, 1u, 2u}
                    : plane == 1 ? std::array<std::size_t, 3>{0u, 2u, 1u} : std::array<std::size_t, 3>{1u, 2u, 0u};
            const std::array<int, 3> origin{plane * 40, -30, 700};   // half metres
            ConditionTrigger shape;
            shape.kind = ConditionTrigger::Kind::Shape;
            shape.name = "Wall";
            shape.x = origin[0] / 2.0;
            shape.y = origin[1] / 2.0;
            shape.z = origin[2] / 2.0;
            shape.plane = plane;
            shape.depth = whole.depth / 2.0;
            for (const Corner &corner : whole.outline) shape.polygon.emplace_back(corner.first / 2.0, corner.second / 2.0);
            const auto swept = CompileConditionScript("avoids(wall)", {}, {shape});
            const auto still = CompileConditionScript("outside(wall)", {}, {shape});
            if (!swept.program || !still.program)
                throw std::runtime_error(swept.error.value_or(still.error.value_or("a shape did not compile")));
            const auto world = [&](const WholePoint &point) {
                Point result{};
                for (std::size_t i = 0u; i < 3u; ++i)
                    result[axes[i]] = static_cast<float>(origin[axes[i]] + point[i]) / 2.0f;
                return result;
            };
            for (int i = 0; i < 4096; ++i) {
                WholePoint p{place(random), place(random), place(random)};
                WholePoint q{place(random), place(random), place(random)};
                if (i % 8 == 0) q = p;
                if (i % 8 == 1) q[2] = p[2];
                if (i % 8 == 2) q[0] = p[0];
                const bool touched = Touches(whole, p, q);
                ++(touched ? hits : misses);
                Check(swept.program->Evaluate(Tick(world(p), 10u), Tick(world(q)), {}) != touched,
                      "a step through or past a shape disagreed with the exact answer");
                Check(still.program->Evaluate(Tick(world(p), 10u), Tick(world(q)), {}) != Touches(whole, q, q),
                      "outside() of a shape disagreed with the exact answer");
            }
        }
    }
    Check(hits > 10000 && misses > 10000, "the shape comparisons were one-sided");

    ConditionTrigger round;
    round.kind = ConditionTrigger::Kind::Shape;
    round.name = "Round";
    round.depth = 1.0;
    const auto corners = [&round](int count) {
        round.polygon.clear();
        for (int i = 0; i < count; ++i)
            round.polygon.emplace_back(10.0 * std::cos(6.283185307179586 * i / count),
                                       10.0 * std::sin(6.283185307179586 * i / count));
    };
    corners(12);
    Check(CompileConditionScript("avoids(round)", {}, {round}).program.has_value(),
          "a shape of twelve corners could not be an anti-trigger");
    for (const int count : {60, 100}) {
        corners(count);
        const auto refused = CompileConditionScript("avoids(round)", {}, {round});
        Check(!refused.program && refused.error && refused.error->find("too many corners") != std::string::npos,
              "a shape with too many corners was not refused in clear words");
    }
    ConditionTrigger pose;
    pose.kind = ConditionTrigger::Kind::Pose;
    pose.name = "Pose 1";
    for (const char *rule : {"avoids(pose1)", "outside(pose1)"})
        Check(!CompileConditionScript(rule, {}, {pose}).program, "a car pose was taken for an anti-trigger");
    std::cout << "Anti Trigger shapes: " << hits << " touching and " << misses << " free steps, all exact\n";
}

void TestRules() {
    using namespace forevertas;
    ConditionTrigger box;
    box.name = "Pit \"Turn\"\\Side # 1";
    box.sizeX = box.sizeY = box.sizeZ = 2.0;
    std::vector<AntiTriggerRule> rules;
    for (const bool enabled : {true, false})
        for (const bool toEnd : {true, false})
            for (const std::int64_t from : {0, 500, 61010}) rules.push_back({box.name, from, 75090, toEnd, enabled});
    for (const AntiTriggerRule &rule : rules) {
        const std::string line = WriteAntiTriggerRule(rule);
        const auto read = ReadAntiTriggerRule(line);
        Check(read && *read == rule, "an anti-trigger was not read back as written");
        const auto compiled = CompileConditionScript(line, {}, {box});
        Check(rule.enabled ? compiled.program && compiled.program->cuda.windows.size() == 1u &&
                                     compiled.program->cuda.windows.front().fromMs == rule.fromMs &&
                                     compiled.program->cuda.windows.front().toMs == rule.toMs
                           : !compiled.program && !compiled.error,
              "an anti-trigger's line did not do what its switch says");
    }
    for (const char *typed : {"always 0.00-1.00: avoids(\"Pit\")", "always 0-1: avoids(pit) # anti-trigger",
                              "always 0.00-1.00: avoids(\"Pit\") and car.gear = 1 # anti-trigger", "# anti-trigger", ""})
        Check(!ReadAntiTriggerRule(typed), "a rule typed by hand was taken for an anti-trigger");

    // the rules' text comes back to the letter, the anti-triggers in order
    for (const char *text : {"", "\n", "car.gear = 1", "car.gear = 1\n", "\n\ncar.gear = 1 # mine\n\n", "/* open\ncar.gear = 1",
                             "/* closed */ car.gear = 1\n#: Saved\ncar.cps > 1\n#:"}) {
        ConditionScriptParts parts{text, rules};
        const std::string script = JoinConditionScript(parts);
        const ConditionScriptParts split = SplitConditionScript(script);
        Check(split.rules == text && split.antiTriggers == rules, "a condition script did not split as it was joined");
        Check(JoinConditionScript(split) == script, "joining a split script changed it");
        const auto compiled = CompileConditionScript(script, {}, {box});
        Check(compiled.program && compiled.program->cuda.windows.size() == rules.size() / 2u,
              "the rules' text hid an anti-trigger after it");
        parts.antiTriggers.clear();
        Check(JoinConditionScript(parts) == text, "a script without anti-triggers changed");
    }

    const std::string line = WriteAntiTriggerRule({box.name, 0, 1000, false, true});
    const std::string off = WriteAntiTriggerRule({box.name, 0, 1000, false, false});
    Check(DescribeConditionScript("") == "none" && DescribeConditionScript("# only\n" + off) == "none" &&
                  DescribeConditionScript("car.gear = 1") == "1 line" &&
                  DescribeConditionScript(line + "\ncar.gear = 1\n" + off + "\ncar.cps > 1\n" + line) ==
                          "2 lines, 2 anti-triggers",
          "a condition script was described wrongly");
    // errors name the anti-trigger, or the line as the rules show it
    const std::string script = line + "\ncar.gear = 1\nnot_a_name = 1";
    const auto wrong = CompileConditionScript(script, {}, {box});
    Check(wrong.error && wrong.error->rfind("Condition line 3", 0u) == 0u &&
                  ConditionErrorInPanel(script, *wrong.error).rfind("Condition line 2", 0u) == 0u,
          "an error did not point at the line the rules show");
    const auto missing = CompileConditionScript(script, {}, {});
    const std::string shown = ConditionErrorInPanel(script, missing.error.value_or(""));
    Check(shown.rfind("Anti-trigger " + box.name, 0u) == 0u && shown.find("column") == std::string::npos,
          "an error in an anti-trigger did not name it");
    std::cout << "Anti Trigger rules: written, read, split and joined; " << shown << '\n';
}

void TestRealSearch(const char *packs, const char *replay) {
    using namespace forevertas;
    SearchRequest request{packs, replay};
    request.backend = PhysicsBackend::OptimizedCpu;
    request.parallelSampleCount = 1u;
    request.simulationHorizonMs = 1600;
    request.baseInputCommands = ParseInputScript("0.00 press up").commands;
    const auto *const insertion = FindModifier(kInputInsertionModifierId);
    const auto *const evaluator = FindEvaluationTarget(kScriptedTargetEvaluationId);
    Check(insertion && evaluator, "missing native anti-trigger fixture options");
    request.modifiers = {{insertion->id, insertion->defaultSettings}};
    auto &pass = request.modifiers.front().settings;
    pass["minTimeMs"] = pass["maxTimeMs"] = "760";
    pass["steerEnabled"] = "false";
    pass["brakeEnabled"] = "true";
    pass["brakeMinCount"] = pass["brakeMaxCount"] = "1";
    pass["brakeMaxHoldMs"] = "0";

    request.evaluationTarget = {evaluator->id, evaluator->defaultSettings};
    auto &target = request.evaluationTarget.settings;
    target["minTimeMs"] = target["maxTimeMs"] = "1500";
    target["script"] = "max car.speed";
    const auto preview = PreviewAttempts(request, 1u);
    Check(preview.attempts.size() == 1u, "anti-trigger could not derive the changed replay trace");
    const auto &base = preview.base.positions;
    const auto &alternate = preview.attempts.front().positions;
    const std::size_t common = std::min(base.size(), alternate.size());
    ConditionTrigger gate;
    gate.name = "Thin Gate";
    std::size_t match = 0u;
    for (std::size_t i = 85u; i < common && !match; ++i) {
        const auto &p = base[i - 1u];
        const auto &q = base[i];
        const double maxChange = std::max({std::abs(static_cast<double>(q[0])-p[0]),
                                           std::abs(static_cast<double>(q[1])-p[1]),
                                           std::abs(static_cast<double>(q[2])-p[2])});
        if (maxChange <= 0.001) continue;
        gate.x = (static_cast<double>(p[0])+q[0])*0.5;
        gate.y = (static_cast<double>(p[1])+q[1])*0.5;
        gate.z = (static_cast<double>(p[2])+q[2])*0.5;
        gate.sizeX = gate.sizeY = gate.sizeZ = maxChange * 0.3;
        if (!Intersects(gate,p,p) && !Intersects(gate,q,q) && Intersects(gate,p,q) &&
            !Intersects(gate,alternate[i-1u],alternate[i]))
            match = i;
    }
    Check(match != 0u, "A12 fixture has no separated between-tick crossing");
    const std::uint32_t cutTime = static_cast<std::uint32_t>((match+1u)*10u);
    const std::string first = std::to_string(cutTime / 1000.0 - 0.01);
    const std::string last = std::to_string(cutTime / 1000.0);
    // Use the canonical spelling (spaces ignored, no fuzzy matching).
    const auto exactRule = CompileConditionScript(
            "always " + first + "-" + last + ": (race.time <= " + first +
            " and outside(\"Thin Gate\")) or (race.time > " + first + " and avoids(\"Thin Gate\"))",
            {}, {gate});
    Check(exactRule.program.has_value(), "anti-trigger exact name validation failed");
    request.condition = exactRule.program;
    target["minTimeMs"] = target["maxTimeMs"] = "800";

    for (const char *id : {kBasicBruteForceSearchId, kTreeSearchId}) {
        const auto *const search = FindSearchAlgorithm(id);
        Check(search != nullptr, "missing native anti-trigger search");
        request.searchAlgorithm = {search->id, search->defaultSettings};
        request.searchAlgorithm.settings["autoPromoteBest"] = "false";
        SearchRunControl bound;
        bound.iterationLimit = 3u;
        bound.sampleBestTimeline = false;
        bound.sampleImprovementTimelines = false;
        const auto result = RunSearch(request, &bound);
        std::cout << id << ": winner " << static_cast<int>(result.winnerSource)
                  << ", attempts " << result.iterations << ", score tick "
                  << result.bestEvaluationTimeMs << ", state tick " << result.bestState.timeMs
                  << ", crossing at " << cutTime << " ms" << std::endl;
        Check(result.iterations == 3u && result.winnerSource == SearchWinnerSource::Mutation &&
              result.bestEvaluationTimeMs == 800.0,
              "the late anti-trigger did not reject the otherwise valid early baseline score");
        if (std::string_view(id) == kTreeSearchId)
            Check(result.bestState.timeMs == 800u, "exact Tree lost the qualified scoring state");
        std::cout << id << ": retained the noncrossing mutation at 800 ms; rejected the baseline crossing "
                  << cutTime-10u << ".." << cutTime << " ms\n";
    }
}

}  // namespace

int main(int argc, char **argv) {
    if (argc != 1 && argc != 3) return 2;
    using namespace forevertas;
    try {
        ConditionTrigger box;
        box.name = "Pit Box";
        box.sizeX = box.sizeY = box.sizeZ = 2.0;
        const auto evaluated = CompileConditionScript("avoids(pitbox)", {}, {box});
        if (!evaluated.program) throw std::runtime_error(evaluated.error.value_or("missing anti-trigger program"));
        const auto avoids = [&](Point before, Point after) {
            return evaluated.program->Evaluate(Tick(before, 10u), Tick(after), {});
        };
        Check(!avoids({-4,0,0},{4,0,0}), "crossing with both ticks outside was missed");
        Check(!avoids({-4,1,1},{4,1,1}), "closed face edge was accepted");
        Check(!avoids({0,0,0},{0,0,0}), "stationary center was accepted");
        Check(!avoids({2,0,0},{1,0,0}), "endpoint on face was accepted");
        Check(avoids({2,0,0},{2,0,0}), "stationary point outside was rejected");
        Check(avoids({-3,0,0},{0,3,0}), "separated diagonal was rejected");

        std::mt19937 random(1801);
        std::uniform_int_distribution<int> distance(-20, 20);
        for (int i = 0; i < 2048; ++i) {
            Point start{}, end{};
            for (std::size_t axis = 0u; axis < 3u; ++axis) {
                start[axis] = static_cast<float>(distance(random)) / 3.0f;
                end[axis] = static_cast<float>(distance(random)) / 3.0f;
            }
            Check(avoids(start, end) != Intersects(box, start, end),
                  "swept condition disagreed with independent interval oracle");
        }

        for (int i = 0; i < 16; ++i) {
            auto shifted = box;
            shifted.x = distance(random) / 5.0;
            shifted.y = distance(random) / 7.0;
            shifted.z = distance(random) / 13.0;
            shifted.sizeX = (i + 1) / 20.0;
            shifted.sizeY = (i + 2) / 3.0;
            shifted.sizeZ = (i + 3) / 2.0;
            const auto checked = CompileConditionScript("avoids(pitbox)", {}, {shifted});
            Check(checked.program.has_value(), "anisotropic box did not compile");
            for (int sample = 0; sample < 128; ++sample) {
                Point start{}, end{};
                for (std::size_t axis = 0u; axis < 3u; ++axis) {
                    start[axis] = static_cast<float>(distance(random)) / 3.0f;
                    end[axis] = static_cast<float>(distance(random)) / 3.0f;
                }
                Check(checked.program->Evaluate(Tick(start, 10u), Tick(end), {}) !=
                              Intersects(shifted, start, end),
                      "translated anisotropic box disagreed with the interval oracle");
            }
        }

        const auto always = CompileConditionScript(
                "always 0.02-0.03: avoids(\"Pit Box\")", {}, {box});
        Check(always.program.has_value(), "anti-trigger could not enter an always window");
        auto outside = Tick({-3,0,0},10u);
        auto crossed = Tick({3,0,0},20u);
        ConditionWindowState safeSibling;
        auto rejected = safeSibling;
        Check(!always.program->Tick(outside, crossed, {}, rejected) &&
              !always.program->Met(rejected), "crossing did not permanently reject the candidate");
        Check(always.program->Tick(outside, Tick({-3,0,0},20u), {}, safeSibling) &&
              always.program->Met(safeSibling), "crossing contaminated another branch");
        Check(!always.program->Tick(crossed, Tick({4,0,0},30u), {}, rejected),
              "later outside tick cleared the disqualification");

        auto ambiguous = box;
        ambiguous.name = "pitbox";
        Check(!CompileConditionScript("avoids(\"Pit Box\")", {}, {ambiguous, box}).program,
              "an ambiguous trigger name did not fail closed");
        auto quote = box;
        quote.name = "Pit \"Turn\"\\Side";
        Check(CompileConditionScript(R"(avoids("Pit \"Turn\"\\Side"))", {}, {quote}).program.has_value(),
              "a quoted or backslashed box name did not round-trip");
        auto shape = box;
        shape.kind = ConditionTrigger::Kind::Shape;   // (no corners)
        Check(!CompileConditionScript("avoids(pitbox)", {}, {shape}).program,
              "a shape without corners silently used box collision semantics");
        TestShapes();
        TestRules();
        auto invalid = box;
        invalid.sizeX = std::numeric_limits<double>::infinity();
        Check(!CompileConditionScript("avoids(pitbox)", {}, {invalid}).program,
              "a box with non-finite dimensions was accepted");
        Check(!CompileConditionScript("avoids(missing)", {}, {box}).program,
              "a missing anti-trigger silently became an unrestricted search");
        std::cout << "Anti Trigger: 4096 independent slab comparisons, sweep/boundary checks, window and name validation\n";
        if (argc == 3) {
            TestRealSearch(argv[1], argv[2]);
            Check(forevertas_tests::CheckAntiTriggerSearches(argv[1], argv[2], PhysicsBackend::OptimizedCpu, 1u),
                  "a search did not reject the attempts that touch its anti-trigger");
        }
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
