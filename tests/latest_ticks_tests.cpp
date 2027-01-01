// The conditions' and Custom targets' reads of the latest ticks on frames
// made here: ticks_at_least, ticks_ago, sum_ticks and max_ticks compiled and
// judged against answers counted from the whole list of frames. No map.
#include "conditions/condition_program.h"

#include <forevervalidator/experimental/temporal_history.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace forevertas;
using State = forevervalidator::experimental::PhysicsSandboxStateView;
using History = forevervalidator::experimental::TemporalHistory;
using Reading = std::optional<double>;

void Check(bool okay, const std::string &why) {
    if (!okay) throw std::runtime_error(why);
}

ConditionProgram Rule(const std::string &source) {
    const auto compiled = CompileConditionScript(source);
    Check(compiled.program.has_value(), source + ": " + compiled.error.value_or("no program"));
    return *compiled.program;
}

ScalarExpressionProgram Value(const std::string &source) {
    const auto compiled = CompileScalarExpression(source);
    Check(compiled.program.has_value(), source + ": " + compiled.error.value_or("no program"));
    return *compiled.program;
}

// One tick: car.points gives its value, or none (not zero) when unset.
struct Frame {
    std::int64_t timeMs = 0;
    std::optional<std::uint32_t> points;
};

State StateOf(const Frame &frame) {
    State state{};
    state.timeMs = static_cast<std::uint32_t>(frame.timeMs);
    state.stuntsScore = frame.points;
    return state;
}

// How many frames up to `last` are consecutive 10 ms ticks.
std::size_t Consecutive(const std::vector<Frame> &frames, std::size_t last) {
    std::size_t count = 1u;
    while (count <= last && frames[last - count + 1u].timeMs - frames[last - count].timeMs == 10) ++count;
    return count;
}

enum class Kind { AtLeast, Ago, Sum, Max };

Reading Expected(const std::vector<Frame> &frames, std::size_t last, Kind kind, unsigned a, unsigned n) {
    const std::size_t width = kind == Kind::Ago ? a + 1u : n;
    if (Consecutive(frames, last) < width) return std::nullopt;
    if (kind == Kind::Ago) {
        const auto &points = frames[last - a].points;
        return points ? Reading(*points) : std::nullopt;
    }
    double total = 0.0, largest = -1.0;
    unsigned matches = 0u;
    for (std::size_t back = n; back-- != 0u;) {
        const auto &points = frames[last - back].points;
        if (!points) return std::nullopt;
        total += *points;
        largest = std::max(largest, static_cast<double>(*points));
        matches += *points > 2u;
    }
    return kind == Kind::Sum ? total : kind == Kind::Max ? largest : matches >= a ? 1.0 : 0.0;
}

std::string Source(Kind kind, unsigned a, unsigned n) {
    switch (kind) {
        case Kind::AtLeast:
            return "ticks_at_least(" + std::to_string(a) + ", " + std::to_string(n) + ", car.points > 2)";
        case Kind::Ago: return "ticks_ago(" + std::to_string(a) + ", car.points)";
        case Kind::Sum: return "sum_ticks(" + std::to_string(n) + ", car.points )";
        case Kind::Max: break;
    }
    return "max_ticks( " + std::to_string(n) + " ,car.points)";
}

void Judge(const std::vector<Frame> &frames, Kind kind, unsigned a, unsigned n) {
    const std::string source = Source(kind, a, n);
    const auto value = Value(source);
    // As a Custom target's value; as a rule; its opposite; and beside a rule
    // that always holds, which must not make an unknown reading count.
    const auto rule = Rule(source + " >= 3"), opposite = Rule(source + " < 3"), either = Rule("1 = 1 or " + source + " = 1");
    History history{};
    ConditionWindowState ruleState, oppositeState, eitherState;
    State previous{};
    for (std::size_t i = 0u; i < frames.size(); ++i) {
        const State now = StateOf(frames[i]);
        const auto expected = Expected(frames, i, kind, a, n);
        const std::string at = source + " at frame " + std::to_string(i);
        value.AdvanceTemporal(previous, now, {}, history);
        for (int again = 0; again < 2; ++again)
            Check(value.ReadTemporal(previous, now, {}, history) == expected, at + ": wrong value");
        Check(rule.Tick(previous, now, {}, ruleState) == (expected && *expected >= 3.0), at + ": wrong rule");
        Check(opposite.Tick(previous, now, {}, oppositeState) == (expected && *expected < 3.0), at + ": wrong opposite");
        Check(either.Tick(previous, now, {}, eitherState) == expected.has_value(), at + ": an unknown reading counted");
        Check(!value.Evaluate(previous, now, {}), at + ": a value without a history");
        previous = now;
    }
}

void Readings() {
    std::uint32_t random = 0x5ca1a7u;
    const auto draw = [&random](std::uint32_t below) {
        random = random * 1664525u + 1013904223u;
        return (random >> 8u) % below;
    };
    std::vector<Frame> frames;
    std::int64_t time = 0;
    for (int i = 0; i < 400; ++i) {
        // a long run first; then a repeated, earlier or skipped tick now and then
        const auto step = i < 80 || draw(23) != 0u ? 10 : draw(3) == 0u ? 0 : draw(2) == 0u ? -30 : 20;
        time = std::max<std::int64_t>(10, time + step);
        frames.push_back({time, i >= 80 && draw(29) == 0u ? std::nullopt : std::optional<std::uint32_t>(draw(6))});
    }
    for (const unsigned n : {1u, 2u, 7u, 8u, 31u, 32u}) {
        Judge(frames, Kind::Sum, 0u, n);
        Judge(frames, Kind::Max, 0u, n);
        Judge(frames, Kind::Ago, n - 1u, 0u);
        for (const unsigned k : {1u, (n + 1u) / 2u, n}) Judge(frames, Kind::AtLeast, k, n);
    }
}

// A reading inside another one, against the same worked out from the whole list
// of frames: the inner one is what it was at each tick the outer one looks at.
struct Nested {
    std::string source;
    std::function<Reading(const std::vector<Frame> &, std::size_t)> value;
};

Nested Points() {
    return {"car.points", [](const std::vector<Frame> &frames, std::size_t at) {
                return frames[at].points ? Reading(*frames[at].points) : std::nullopt;
            }};
}

Nested Around(Kind kind, unsigned a, unsigned n, const Nested &inner) {
    std::string source;
    switch (kind) {
        case Kind::AtLeast: source = "ticks_at_least(" + std::to_string(a) + ", " + std::to_string(n) + ", " + inner.source + " > 2)"; break;
        case Kind::Ago: source = "ticks_ago(" + std::to_string(a) + ", " + inner.source + ")"; break;
        case Kind::Sum: source = "sum_ticks(" + std::to_string(n) + ", " + inner.source + ")"; break;
        case Kind::Max: source = "max_ticks(" + std::to_string(n) + ", " + inner.source + ")"; break;
    }
    const auto work = [kind, a, n, inner](const std::vector<Frame> &frames, std::size_t at) -> Reading {
        const std::size_t width = kind == Kind::Ago ? a + 1u : n;
        if (Consecutive(frames, at) < width) return std::nullopt;
        if (kind == Kind::Ago) return inner.value(frames, at - a);
        double total = 0.0, largest = -std::numeric_limits<double>::infinity();
        unsigned matches = 0u;
        for (std::size_t back = n; back-- != 0u;) {
            const auto value = inner.value(frames, at - back);
            if (!value) return std::nullopt;
            total += *value;
            largest = std::max(largest, *value);
            matches += *value > 2.0;
        }
        return kind == Kind::Sum ? total : kind == Kind::Max ? largest : matches >= a ? 1.0 : 0.0;
    };
    // Worked out once a frame of the test's one list: eight inside each other ask for 32 to the power of 5.
    return {source, [work, known = std::make_shared<std::vector<std::optional<Reading>>>()](
                            const std::vector<Frame> &frames, std::size_t at) -> Reading {
                known->resize(frames.size());
                auto &value = (*known)[at];
                if (!value) value = work(frames, at);
                return *value;
            }};
}

void Nesting() {
    std::uint32_t random = 0x1ee7u;
    const auto draw = [&random](std::uint32_t below) {
        random = random * 1664525u + 1013904223u;
        return (random >> 8u) % below;
    };
    std::vector<Frame> frames;
    std::int64_t time = 0;
    for (int i = 0; i < 900; ++i) {
        // (long enough at first for eight functions of 32 ticks inside each other: 249 ticks)
        time += i < 300 || draw(61) != 0u ? 10 : 20;
        frames.push_back({time, i >= 300 && draw(71) == 0u ? std::nullopt : std::optional<std::uint32_t>(draw(6))});
    }
    const auto points = Points();
    std::vector<Nested> cases{
            Around(Kind::Ago, 5u, 0u, Around(Kind::AtLeast, 2u, 4u, points)),
            Around(Kind::Sum, 0u, 6u, Around(Kind::Ago, 3u, 0u, points)),
            Around(Kind::Max, 0u, 7u, Around(Kind::Sum, 0u, 5u, points)),
            Around(Kind::AtLeast, 2u, 5u, Around(Kind::Max, 0u, 2u, points)),
            Around(Kind::Ago, 0u, 0u, Around(Kind::Ago, 0u, 0u, points)),
            Around(Kind::Ago, 31u, 0u, Around(Kind::Sum, 0u, 32u, points)),
            Around(Kind::Max, 0u, 3u, Around(Kind::Sum, 0u, 4u, Around(Kind::Ago, 2u, 0u, Around(Kind::AtLeast, 1u, 3u, points)))),
    };
    auto deepest = points;
    for (const auto kind : {Kind::Max, Kind::Ago, Kind::Sum, Kind::Max, Kind::Ago, Kind::Max, Kind::Ago, Kind::Max})
        deepest = Around(kind, 31u, 32u, deepest);
    cases.push_back(deepest);
    // two beside each other inside one, and one beside it
    const auto one = Around(Kind::Ago, 2u, 0u, points), two = Around(Kind::Sum, 0u, 3u, points), three = Around(Kind::AtLeast, 1u, 2u, points);
    const auto both = [](const Nested &a, const Nested &b) {
        return Nested{a.source + " + 10 * " + b.source, [a, b](const std::vector<Frame> &f, std::size_t at) -> Reading {
                          const auto x = a.value(f, at), y = b.value(f, at);
                          return x && y ? Reading(*x + 10.0 * *y) : std::nullopt;
                      }};
    };
    cases.push_back(both(Around(Kind::Max, 0u, 4u, both(one, two)), three));
    cases.push_back(both(three, Around(Kind::Sum, 0u, 4u, both(three, Around(Kind::Ago, 1u, 0u, two)))));
    for (const auto &test : cases) {
        const auto value = Value(test.source);
        const auto rule = Rule(test.source + " >= 3");
        History history{};
        ConditionWindowState state;
        State previous{};
        unsigned known = 0u;
        for (std::size_t i = 0u; i < frames.size(); ++i) {
            const State now = StateOf(frames[i]);
            const auto expected = test.value(frames, i);
            known += expected.has_value();
            value.AdvanceTemporal(previous, now, {}, history);
            Check(value.ReadTemporal(previous, now, {}, history) == expected, test.source + " at frame " + std::to_string(i) + ": wrong value");
            Check(rule.Tick(previous, now, {}, state) == (expected && *expected >= 3.0), test.source + ": wrong rule");
            previous = now;
        }
        Check(known > 20u, test.source + ": never had a value");
    }
    // The run is followed from early enough: ticks 5 + 4 - 1 back for the first.
    Check(Rule("ticks_ago(5, ticks_at_least(2, 4, car.points > 2))").FirstTemporalScoringTickMs(500, 10u) == 420 &&
          Rule("once 0.5-0.6: max_ticks(8, sum_ticks(8, ticks_ago(4, car.points))) > 1").FirstWindowTickMs(10u) == 320 &&
          Rule(deepest.source + " > 1").FirstTemporalScoringTickMs(5000, 10u) == 5000 - 2480,
          "wrong first tick to follow for a reading inside another one");
    // Lines with and without a window, each with a reading inside another one.
    const auto lines = Rule("sum_ticks(2, ticks_ago(1, car.points)) = 5\n"
                            "once 0.03-0.03: ticks_ago(1, ticks_at_least(2, 2, car.points > 0))\n"
                            "always 0.04-0.05: max_ticks(2, sum_ticks(2, car.points)) >= 1");
    ConditionWindowState state;
    State previous{};
    std::string held;
    const std::uint32_t values[] = {2u, 3u, 0u, 1u, 0u};
    for (int i = 0; i < 5; ++i) {
        const auto now = StateOf({10 * (i + 1), values[i]});
        held += lines.Tick(previous, now, {}, state) ? '1' : '0';
        previous = now;
    }
    Check(held == "00100" && lines.Met(state), "lines with readings inside others got mixed up: " + held);
}

// Copies of an attempt go on by themselves, a new attempt starts with nothing.
void Attempts() {
    const auto rule = Rule("sum_ticks(3, car.points) = 3 and ticks_at_least(3, 3, car.points = 1)");
    ConditionWindowState base;
    State previous{};
    for (const std::int64_t time : {10, 20}) {
        const auto now = StateOf({time, 1u});
        Check(!rule.Tick(previous, now, {}, base), "a rule held before its ticks were there");
        previous = now;
    }
    ConditionWindowState left = base, right = base, fresh;
    const auto one = StateOf({30, 1u}), zero = StateOf({30, 0u});
    Check(rule.Tick(previous, one, {}, left), "a copied attempt lost its ticks");
    Check(!rule.Tick(previous, zero, {}, right), "a copied attempt read another one's tick");
    Check(!rule.Tick(previous, one, {}, fresh), "a new attempt read an earlier one's ticks");
    Check(rule.Tick(previous, one, {}, base), "the attempt copied from changed");
}

// Every reading has its own ticks: among the lines, the windows, and beside
// each other in an expression.
void Places() {
    const auto value = Value("1000 * ticks_ago(1, car.points) + 100 * ticks_at_least(2, 2, car.points > 0)"
                             " + 10 * sum_ticks(2, car.points) + max_ticks(2, car.points)");
    History history{};
    State previous{};
    const std::uint32_t points[] = {2u, 3u, 0u, 1u};
    const double expected[] = {0.0, 2153.0, 3033.0, 11.0};
    for (int i = 0; i < 4; ++i) {
        const auto now = StateOf({10 * (i + 1), points[i]});
        value.AdvanceTemporal(previous, now, {}, history);
        Check(value.ReadTemporal(previous, now, {}, history) == (i == 0 ? Reading() : Reading(expected[i])),
              "the readings of one expression got mixed up");
        previous = now;
    }
    const auto rules = Rule("sum_ticks(2, car.points) >= 1\n"
                            "once 0.02-0.03: ticks_ago(1, car.points) = 2\n"
                            "always 0.03-0.04: max_ticks(2, car.points) >= 1\n"
                            "ticks_at_least(1, 3, car.points = 3)");
    ConditionWindowState state;
    previous = {};
    std::string held;
    for (int i = 0; i < 4; ++i) {
        const auto now = StateOf({10 * (i + 1), points[i]});
        held += rules.Tick(previous, now, {}, state) ? '1' : '0';
        previous = now;
    }
    Check(held == "0011" && rules.Met(state), "lines with and without a window got mixed up: " + held);
    // The rule of a window reads the ticks before it, not after it.
    Check(rules.FirstWindowTickMs(10u) == 10 && rules.FirstTemporalScoringTickMs(500, 10u) == 480,
          "wrong first tick to follow");
    // A rule on the last improvement that is passed over keeps the others' places.
    const auto seeded = Rule("last_improvement.speed > 5 and ticks_ago(0, car.points) = 9\nticks_ago(0, car.points) = 1");
    ConditionWindowState seededState;
    ConditionExecutionContext seed;
    seed.seedLastImprovement = true;
    Check(seeded.Tick({}, StateOf({10, 1u}), seed, seededState), "a rule passed over took another one's place");
}

void Language() {
    const auto refused = [](const std::string &source) {
        Check(!CompileConditionScript(source + " = 1").program && !CompileScalarExpression(source).program,
              "accepted: " + source);
    };
    for (const std::string counts : {"0,1", "2,1", "1,0", "1,33", "1.5,2", "1,2.1", "1+0,2", "car.y,2", "-1,2", "0x1,2", "+1,2", "1e0,2"})
        refused("ticks_at_least(" + counts + ",input.brake = 1)");
    for (const std::string count : {"32", "-1", "1.0", "car.y", ""}) refused("ticks_ago(" + count + ", car.y)");
    for (const std::string name : {"sum_ticks", "max_ticks"})
        for (const std::string count : {"0", "33", "2.5", "4294967297"}) refused(name + "(" + count + ", car.y)");
    for (const std::string body : {"iterations", "time_since(last_restart.time)", "last_improvement.speed", "last_improvement.time",
                                   "car.position"}) {
        refused("sum_ticks(2, " + body + ")");
        refused("max_ticks(3, sum_ticks(2, " + body + "))");
        refused("ticks_at_least(1, 2, " + body + " > 0)");
    }
    refused("ticks_at_least(1, 2, car.y)");
    // ticks_at_least is a rule by itself, the others are numbers.
    for (const std::string rule : {"ticks_at_least(2, 3, car.y > 1)", "(ticks_at_least(2, 3, car.y > 1))",
                                   "ticks_ago(5, ticks_at_least(2, 3, car.y > 1))", "ticks_ago(5, ticks_ago(4, ticks_at_least(2, 3, car.y > 1)))",
                                   "ticks_at_least(1, 9, ticks_at_least(2, 3, car.y > 1)) or car.y < 9",
                                   "ticks_at_least(2, 3, car.y > 1) and car.y < 9",
                                   "once 1-2: ticks_at_least(2, 3, car.y > 1 or car.y < 0) or car.y < 9"})
        static_cast<void>(Rule(rule));
    for (const std::string rule : {"sum_ticks(2, car.y)", "ticks_ago(5, car.y)", "sum_ticks(5, ticks_at_least(2, 3, car.y > 1))",
                                   "ticks_ago(5, ticks_at_least(2, 3, car.y > 1) + 1)", "ticks_at_least(2, 3, car.y > 1) + 1", "1 + ticks_at_least(2, 3, car.y > 1)",
                                   "ticks_at_least(2, 3, car.y > 1) car.y"})
        Check(!CompileConditionScript(rule).program, "accepted as a rule: " + rule);
    for (const std::string source : {"ticks_ago(1, car.y)", "ticks_at_least(1, 1, car.y > 0)"})
        Check(!CompileTelemetryExpression(source, {}).program, "the telemetry accepted " + source);
    // A count may be a number a let names, not a calculation.
    const std::string lets = "let n = 3\nlet same = n\nlet least = 2\n";
    for (const std::string rule : {"sum_ticks(@, car.y) > 1", "max_ticks( @ , car.y) > 1", "ticks_ago(@, car.y) > 1",
                                   "ticks_at_least(2, @, car.y > 1)"}) {
        const auto with = [&rule](const std::string &count) { return std::string(rule).replace(rule.find('@'), 1u, count); };
        const auto written = Rule(with("3")).cuda.instructions;
        for (const std::string count : {"n", "same", "(3)"}) {
            const auto named = Rule(lets + with(count)).cuda.instructions;
            Check(named.size() == written.size() && named.front().opcode == written.front().opcode &&
                  named.front().x == written.front().x && named.front().y == written.front().y &&
                  named.front().z == written.front().z, "another count than the let's: " + with(count));
        }
        for (const std::string value : {"1 + 2", "33", "2.5", "-3", "car.y"})
            Check(!CompileConditionScript("let n = " + value + "\n" + with("n")).program, "accepted as a count: " + value);
        for (const std::string count : {"(3", "3)", "()", "((3)"})
            Check(!CompileConditionScript(with(count)).program, "accepted as a count: " + count);
    }
    static_cast<void>(Rule(lets + "ticks_at_least(least, n, car.y > 1)"));
    // At most eight in all.
    std::string sum = "ticks_ago(0, car.y)", lines = "ticks_ago(0, car.y) > 0";
    for (int count = 2; count <= 9; ++count) {
        sum += " + max_ticks(" + std::to_string(count) + ", car.y)";
        lines += "\nonce 1-2: ticks_at_least(1, " + std::to_string(count) + ", car.y > 0)";
        Check(CompileScalarExpression(sum).program.has_value() == (count <= 8), "wrong limit in an expression");
        if (count <= 4) Check(CompileConditionScript(lines).program.has_value(), "refused lines within the limit");
    }
    // (those inside another one count too)
    std::string inside = "car.y";
    for (int count = 1; count <= 9; ++count) {
        inside = "ticks_ago(1, " + inside + ")";
        Check(CompileScalarExpression(inside).program.has_value() == (count <= 8) &&
              CompileConditionScript(inside + " > 0").program.has_value() == (count <= 8), "wrong limit inside each other");
    }
    std::string nine = "ticks_ago(0, car.y) > 0";
    for (int count = 0; count < 8; ++count) nine += "\nticks_at_least(1, 2, car.y > 0)";
    Check(!CompileConditionScript(nine).program, "accepted nine readings over the lines");
}

// The storage itself: only the channels in use, sums from the oldest tick.
void Storage() {
    static_assert(History::Bytes(8u) == sizeof(History) && History::Bytes(1u) < 600u);
    History history{};
    const double terms[] = {1e16, -1e16, 1.0};
    for (int i = 0; i < 3; ++i) {
        history.Begin(10 * i, 10u, 1u, 2u);
        history.ticks.Record(0u, true, i != 1);
        history.scalars.Record(0u, true, terms[i]);
        history.scalars.Record(1u, true, std::numeric_limits<double>::max());
    }
    Check(history.scalars.Sum(0u, 3u).known && history.scalars.Sum(0u, 3u).value == 1.0, "a sum not from the oldest tick");
    Check(!history.scalars.Sum(1u, 2u).known && history.scalars.Maximum(1u, 2u).known, "an infinite sum");
    Check(history.ticks.AtLeast(0u, 2u, 3u).holds && !history.ticks.AtLeast(0u, 3u, 3u).holds, "wrong count");
    history.scalars.Record(0u, true, std::nan(""));
    Check(!history.scalars.Ago(0u, 0u).known && history.scalars.Ago(0u, 1u).known, "a value that is not a number");
    history.Clear();
    Check(!history.ticks.AtLeast(0u, 1u, 1u).known && !history.scalars.Ago(0u, 0u).known, "a cleared history knew a tick");
    history.Begin(30, 10u, 1u, 2u);
    history.scalars.Record(0u, true, 4.0);
    Check(!history.scalars.Ago(0u, 1u).known && history.scalars.Ago(0u, 0u).value == 4.0, "a cleared history went on");
}
}  // namespace

int main() {
    try {
        Readings();
        Nesting();
        Attempts();
        Places();
        Language();
        Storage();
        std::cout << "reads of the latest ticks: values, readings inside others, attempts, places, language and storage\n";
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
