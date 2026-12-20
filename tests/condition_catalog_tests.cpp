#include "conditions/condition_catalog.h"
#include "conditions/condition_program.h"
#include "evaluators/scripted_target_evaluator.h"
#include "numeric_locale_guard.h"

#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_set>
#include <utility>

namespace {
std::string Reference() {
    std::ostringstream out;
    out << "# Condition and Custom-Target Reference\n\n"
           "Generated from the parser's symbol catalog. Regenerate with "
           "`forevertas-condition-catalog-tests --write-doc docs/CONDITIONS.md`.\n\n"
           "## Setup and Preflight\n\n"
           "ForeverTAS runs standalone against a readable installed TMUF Packs directory "
           "and a replay or Challenge.Gbx. No in-game plugin is required for local search. "
           "The scenario supplies the map, not the control script. An empty base script "
           "is valid and means no scripted controls; File > Extract inputs from replay "
           "imports replay controls. Exported scripts are text; applying them in a game is a "
           "separate workflow and may require an external tool.\n\n"
           "Start remains disabled while the validation message identifies invalid paths, "
           "script syntax, horizon, target/pass windows, conditions, or an unavailable "
           "backend. Correct that message and recheck. Device/runtime errors discovered "
           "during loading are reported separately. Choose CPU Reference or CPU Optimized "
           "when a GPU route is unavailable; this is not an automatic fallback.\n\n"
           "## Syntax\n\n"
           "Conditions use one boolean expression per line; all non-comment lines must hold. "
           "Comparisons are `> < >= <= = == !=` (`=` and `==` are equivalent). "
           "Combine comparisons with `AND`/`&&` and `OR`/`||`; AND binds more tightly "
           "than OR, and parentheses override precedence. Arithmetic is `+ - * /` "
           "with parentheses and binds more tightly than comparisons. Names are "
           "case-insensitive. Vectors are accepted by `distance`; vector literals contain "
           "three numbers, e.g. `(0, 0, 0)`. Boolean fields are numeric 0 or 1. "
           "Invalid expressions produce a line/column diagnostic.\n\n"
           "`#` and `//` start comments outside double-quoted external variable names, "
           "including inline comments. Quoted names may escape quotes and backslashes "
           "with a backslash. Comment-only conditions impose no constraint. Each condition "
           "script or individual custom-target expression is limited to 16,384 source "
           "bytes, 64 nesting levels, 2048 instructions, and 32 stacked values. "
           "Arithmetic and comparisons require scalars; use `distance` for vectors.\n\n"

           "`let NAME = VALUE` names a value (a number, a vector or any expression, "
           "which may use names defined above it) in conditions and custom targets: "
           "the lines below read `NAME` as `(VALUE)`, and a later `let` of the same "
           "name replaces it from there on. Example: `let limit = 300` then "
           "`kmh(car.speed) > limit`. Saved targets and conditions show some of their "
           "lets as inputs. A let can't take a name the scripts already use (`car`, "
           "`race`, `min`...).\n\n"

           "Custom targets use `min EXPRESSION`, `max EXPRESSION`, or "
           "`target VALUE EXPRESSION`, one per line. Search-clock values are not "
           "car-state objectives and are rejected there. `car.prev.` reads any car or "
           "wheel value as the previous tick left it (`car.prev.wheels.frontleft.groundcontact`, "
           "`car.prev.gear`), not another candidate's; a search on a graphics card reads at "
           "most 8 different ones besides the position, speeds and angles. Conditions filter "
           "eligible observations; they do not stop the simulation.\n\n"
           "To reach a state as early (or as late) as possible, use the Time target: "
           "it scores the first tick in its evaluation window on which every "
           "condition holds, at 10 ms tick precision. A run whose conditions never "
           "hold has no score, not a zero-time success.\n\n"
           "For multilap constraints use `car.completed_laps >= 1` (alias `car.laps`) "
           "to require the first finish passage, or the Time target with that "
           "condition to reach it as early as possible. `car.cps` counts accepted "
           "ordinary checkpoints cumulatively across laps and deliberately excludes "
           "finish passages.\n\n"
           "The Properties and functions panel is always shown below both editors. "
           "It browses names as a tree: `car` opens to `car.prev`, `car.wheels` and the "
           "other car properties, so each level stays short. While you type in the "
           "editor, its search follows the word at the caret: the text before the last "
           "dot opens that branch and the rest filters it. Ctrl+Space moves focus to the "
           "results for keyboard selection. Selecting an entry replaces the word at the "
           "caret with the canonical spelling. Aliases remain valid.\n\n"
           "## Triggers\n\n"
           "The map's boxes, shapes and car poses (the Triggers panel) are named in "
           "conditions, custom targets and the telemetry. A name matches whatever its "
           "case and spaces: `box1` is \"Box 1\", `lshape` is \"L shape\"; quote it for "
           "the exact name, `inside(\"Uber box\")`. A name the map doesn't have is an "
           "error (`no trigger called 'box9' on this map`). A search uses the triggers "
           "as they are when it starts: moving one later changes nothing for it.\n\n"
           "- `inside(NAME)` holds while the car's position (`car.position`) is in that "
           "box or shape at the tick being judged. A box is aligned with the map's axes, "
           "its faces included. A shape is its polygon on its plane, from its origin up "
           "to its depth along the plane's normal, edges and faces included. A car pose "
           "has no inside: `inside(pose1)` is an error. It is a condition by itself, "
           "combined with `and`, `or` and brackets like a comparison, not a number "
           "(`inside(box1) = 1` is an error): `inside(box1) and kmh(car.speed) > 300`. "
           "In the telemetry, `{inside(box1)}` shows 1 or 0. Custom targets can't use "
           "it; use the distance there.\n"
           "- `distance(POINT, NAME)` is the distance in metres from POINT to the "
           "trigger: to the nearest point of a box or shape (0 inside it), to a car "
           "pose's position. POINT is `car.position`, `car.prev.position` or a point "
           "`(x, y, z)` (any vector for a car pose). Conditions "
           "(`distance(car.position, shape1) < 2`), custom targets "
           "(`min distance(car.position, box1)`) and the telemetry can use it.\n\n"
           "Both are made of the operations every engine already runs (CPU, CUDA, HIP, "
           "Approximate), so they work on all of them. They take instructions from the "
           "2048 of a line or expression: about 25 for `inside` of a box and 60 for its "
           "distance; for a shape, about 10 per corner for `inside` (more when the "
           "polygon is concave) and about 100 per corner for its distance. A custom "
           "target searched on a graphics card (or on several devices) has 256 "
           "operations for all its lines together: a shape's distance there needs a "
           "search on this computer's CPU alone.\n\n"
           "## Telemetry\n\n"
           "The race view's Scripted telemetry is text with values in braces, each "
           "an expression of this language (or a comparison: 1 when it holds, else 0) "
           "on the shown run at the shown time, with an optional `:N` for N decimals "
           "(2 by default): `Speed {kmh(car.speed):1} km/h`. Names marked "
           "telemetry only come from the race view (the camera, the target's readout); "
           "a text name is written alone in its braces. Search values (conditions only) "
           "are not the run's and are refused there. `{{` and `}}` write braces.\n\n"
           "## Symbols\n\n"
           "| Name | Aliases | Type | Units | Context | Meaning |\n"
           "| --- | --- | --- | --- | --- | --- |\n";
    for (const auto &entry : forevertas::ConditionSymbols()) {
        out << "| `" << entry.name << "` | ";
        for (std::size_t i = 0; i < entry.aliases.size(); ++i)
            out << (i ? ", " : "") << '`' << entry.aliases[i] << '`';
        out << " | " << entry.type << " | " << entry.units << " | "
            << (entry.telemetryOnly ? "telemetry only"
                : entry.conditionsOnly ? "conditions only" : "conditions, custom targets and telemetry")
            << " | " << entry.description << " |\n";
    }
    out << "\n## Functions\n\n| Function | Aliases | Result | Units | Context | Meaning | Example |\n"
           "| --- | --- | --- | --- | --- | --- | --- |\n";
    for (const auto &entry : forevertas::ConditionFunctions()) {
        out << "| `" << entry.name << "` | ";
        for (const auto &alias : entry.aliases) out << '`' << alias << '`';
        out << " | " << entry.type << " | " << entry.units << " | "
            << (entry.needsPointTarget ? "point-target conditions"
                : entry.conditionsOnly ? "conditions only"
                : entry.notInCustomTargets ? "conditions and telemetry"
                                           : "conditions, custom targets and telemetry")
            << " | " << entry.description << " | `" << entry.example << "` |\n";
    }
    out << "\n`variable`/`var` resolve constants supplied by the caller. The application "
           "currently supplies only the vector `bf_target_point`, and only to conditions "
           "when the Point target is selected. Other names are rejected, not silently zero.\n";
    return out.str();
}
}

int main(int argc, char **argv) {
    using namespace forevertas;
    bool okay = true;
    std::unordered_set<std::string> names;
    const auto check = [&](bool valid, const std::string &name) {
        if (!valid) std::cerr << "Catalog mismatch: " << name << '\n';
        okay &= valid;
    };
    for (const auto &entry : ConditionSymbols()) {
        auto spellings = entry.aliases;
        spellings.push_back(entry.name);
        for (const auto &name : spellings) {
            check(names.insert(name).second, name + " is duplicated");
            if (entry.type == "geometry") {
                // a wheel's shape: only distance() takes it, either way round
                check(!CompileScalarExpression(name).program, name + " alone");
                for (const std::string &expression : {"distance(" + name + ", (0,0,0))", "distance((0,0,0), " + name + ")"}) {
                    const auto compiled = CompileScalarExpression(expression);
                    check(compiled.program && compiled.program->instructions.back().value == entry.value &&
                                  compiled.program->instructions.back().opcode ==
                                          forevervalidator::experimental::PhysicsSandboxCudaConditionOpcode::WheelShapeDistance,
                          expression);
                    check(CompileConditionScript(expression + " >= 0").program.has_value(), expression + " in conditions");
                }
                continue;
            }
            if (entry.telemetryOnly) {
                // the telemetry's alone: refused elsewhere, a value there (text: alone in its braces)
                const std::string expression = entry.type == "vector" ? "distance(" + name + ", (0,0,0))" : name;
                check(!CompileScalarExpression(expression).program, name + " outside the telemetry");
                check(!CompileConditionScript(expression + " >= 0").program, name + " in conditions");
                check(CompileTelemetryExpression(expression, {}).program.has_value() == (entry.type != "text"),
                      name + " in the telemetry");
                continue;
            }
            check(CompileTelemetryExpression(entry.type == "vector" ? "distance(" + name + ", (0,0,0))" : name, {})
                                  .program.has_value() == !entry.conditionsOnly,
                  name + " in the telemetry");
            const std::string expression = entry.type == "vector"
                    ? "distance(" + name + ", (0,0,0))" : name;
            const auto scalar = CompileScalarExpression(expression);
            check(scalar.program && scalar.program->instructions.front().value == entry.value &&
                          scalar.program->instructions.front().x == entry.component, name);
            check(CompileConditionScript(expression + " >= 0").program.has_value(), name);
            auto settings = DefaultScriptedTargetOptionSettings();
            settings["script"] = "max " + expression;
            check(ValidateScriptedTargetOptionSettings(settings, 10).has_value() == entry.conditionsOnly,
                  name + " context");
        }
    }
    const ConditionVariables variables{{"bf_target_point", {1, 2, 3, true}}};
    // the map's triggers the examples name
    ConditionTrigger box;
    box.name = "Box 1";
    box.sizeX = box.sizeY = box.sizeZ = 10.0;
    const ConditionTriggers triggers{box};
    for (const auto &entry : ConditionFunctions()) {
        auto spellings = entry.aliases;
        spellings.push_back(entry.name);
        for (const auto &name : spellings) {
            std::string expression = name + entry.example.substr(entry.name.size());
            if (entry.type == "boolean") {
                // a condition by itself (not a number), shown 1 or 0 in the telemetry
                check(CompileConditionScript(expression, variables, triggers).program.has_value(), expression);
                check(!CompileScalarExpression(expression, variables, triggers).program, expression + " as a number");
                check(CompileTelemetryExpression(expression, {}, triggers).program.has_value(),
                      expression + " in the telemetry");
                auto settings = DefaultScriptedTargetOptionSettings();
                settings["script"] = "max " + expression;
                settings["triggers"] = EncodeConditionTriggers(triggers);
                check(ValidateScriptedTargetOptionSettings(settings, 10).has_value() == entry.notInCustomTargets,
                      expression + " context");
                continue;
            }
            if (entry.type == "vector") expression = "distance(" + expression + ", (0,0,0))";
            check(CompileScalarExpression(expression, variables).program.has_value(), expression);
            check(CompileConditionScript(expression + " >= 0", variables).program.has_value(), expression);
            if (!entry.needsPointTarget) {
                auto settings = DefaultScriptedTargetOptionSettings();
                settings["script"] = "max " + expression;
                check(ValidateScriptedTargetOptionSettings(settings, 10).has_value() == entry.conditionsOnly,
                      expression + " context");
            }
        }
    }
    check(!CompileScalarExpression("distance(var(\"bf_target_point\"),(0,0,0))").program,
          "point target must not exist outside its context");
    // Windowed rules: `always A-B:` on each tick of its window, `once A-B:` on one
    {
        const auto compiled = CompileConditionScript("kmh(car.speed) > 10\nalways 1-2: car.y > 0\nonce 1.5..3: car.x > 5");
        check(compiled.program && compiled.program->cuda.windows.size() == 2u &&
                      !compiled.program->cuda.windows[0].once && compiled.program->cuda.windows[0].fromMs == 1000 &&
                      compiled.program->cuda.windows[0].toMs == 2000 && compiled.program->cuda.windows[1].once &&
                      compiled.program->cuda.windows[1].fromMs == 1500 && compiled.program->WindowsEndMs() == 3000,
              "always/once lines read");
        const auto runOf = [&](float yAt1500, float xAt2500) {
            ConditionWindowState windows;
            forevervalidator::experimental::PhysicsSandboxStateView previous{}, current{};
            bool counted = false;
            for (std::uint64_t time = 10; time <= 3500; time += 10) {
                current.timeMs = time;
                current.car.linearSpeed = {5.0f, 0.0f, 0.0f};   // 18 km/h
                current.car.position = {time == 2500 ? xAt2500 : 0.0f, time == 1500 ? yAt1500 : 1.0f, 0.0f};
                counted |= compiled.program->Tick(previous, current, {}, windows);
                previous = current;
            }
            return std::pair{counted && compiled.program->Met(windows), windows.failed};
        };
        check(runOf(1.0f, 6.0f) == std::pair{true, false}, "a run meeting both windows counts");
        check(runOf(-1.0f, 6.0f) == std::pair{false, true}, "an always rule failing on one tick fails the run");
        check(runOf(1.0f, 0.0f) == std::pair{false, true}, "a once rule never met fails the run");
        check(!CompileConditionScript("always 2-1: car.y > 0").program, "a window ending before it starts");
        check(!CompileConditionScript("once 2-3:").program, "a window without a rule");
        check(!CompileConditionScript("always two: car.y > 0").program, "a window without times");
        check(CompileConditionScript("always 0-30: car.y > 0").program.has_value(), "a windowed rule alone");
        check(CompileConditionScript("alwaysgreen > 0").error.has_value() &&
                      CompileConditionScript("onceupon > 1").error.has_value(),
              "names starting with always/once are no prefixes");
    }
    // A wheel's geometry: its ellipsoid where the body and its suspension have it
    {
        forevervalidator::experimental::PhysicsSandboxStateView state{};
        // the body turned a quarter about y (its x along world -z), at (10, 2, 5)
        state.body = {{0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {10.0f, 2.0f, 5.0f}};
        state.wheelShapes[0].onBody.translation = {0.863f, 0.352f, 1.782f};
        state.wheelShapes[0].radii = {0.182f, 0.364f, 0.364f};
        // the wheel's centre in the world: 0.863 x + 0.352 y + 1.782 z + (10, 2, 5)
        const double cx = 10.0 + 1.782, cy = 2.0 + 0.352, cz = 5.0 - 0.863;
        const auto at = [&](double x, double y, double z) {
            std::ostringstream out;
            out.precision(17);
            out << "distance(car.wheels.frontleft.geometry, (" << x << ", " << y << ", " << z << "))";
            return out.str();
        };
        const std::pair<std::string, double> cases[] = {
                {at(cx, cy, cz), -0.182},                        // its centre: the nearest face is its side
                {at(cx, cy + 1.0, cz), 1.0 - 0.364},             // above it
                {at(cx, cy, cz - 1.0), 1.0 - 0.182},             // beside it, along the body's x
                {at(cx + 0.5, cy + 0.5, cz), std::sqrt(0.5) - 0.364},
                {at(cx, cy + 0.3, cz - 0.3), 0.1736207392656099}};   // (sampled: the ellipse's nearest point)
        for (const auto &[expression, expected] : cases) {
            const auto compiled = CompileScalarExpression(expression);
            const auto value = compiled.program ? compiled.program->Evaluate(state, state, {}) : std::nullopt;
            check(value && std::abs(*value - expected) < 1e-6,
                  expression + ": " + (value ? std::to_string(*value) : compiled.error.value_or("no value")));
        }
        const auto missing = CompileScalarExpression("distance(car.wheels.backright.geometry, (0,0,0))");
        check(missing.program && !missing.program->Evaluate(state, state, {}), "a wheel without a shape has no distance");
        std::vector<ConditionTrigger> triggers(1);
        triggers[0].name = "box1";
        check(!CompileConditionScript("distance(car.wheels.frontleft.geometry, box1) < 1", {}, triggers).program,
              "a wheel's geometry measures to points only");
        check(!CompileConditionScript("car.wheels.frontleft.geometry > 1").program, "a wheel's geometry alone");
    }
    // Numbers read the same under a decimal-comma locale (French, German), as
    // on a lent machine whose environment sets one.
    {
        NumericLocaleGuard locale;
        check(locale.ActivateCommaDecimalLocale(), "no comma-decimal locale is installed for testing");
        const forevervalidator::experimental::PhysicsSandboxStateView state{};
        const std::pair<const char *, double> cases[] = {
                {"distance((264,9.8,26),(264,0,26))", 9.8},
                {"distance((264, 10, 26),(264,0,26))", 10.0},
                {"distance((3 ,0 ,4),(0,0,0))", 5.0},
                {"2.5 * 2", 5.0},
                {"-1.5e1", -15.0},
                {"+0x10 + .5", 16.5}};
        for (const auto &[expression, expected] : cases) {
            const auto compiled = CompileScalarExpression(expression);
            const auto value = compiled.program ? compiled.program->Evaluate(state, state, {}) : std::nullopt;
            check(value && std::abs(*value - expected) < 1e-12,
                  std::string(expression) + (compiled.error ? ": " + *compiled.error : std::string(" read wrong")));
        }
        check(CompileConditionScript("distance(car.position, (264,9.8,26)) < 1").program.has_value(),
              "a condition's vector literal under a decimal-comma locale");
    }
    // named values: `let NAME = VALUE`, read as (VALUE) below it, members
    // and functions of the same name left, line numbers kept
    {
        const ScriptLetsResult lets = ExpandScriptLets(
                "let limit = 300\nlet Spot = (1, 2, 3)\n# limit in a comment\n"
                "kmh(car.speed) > limit and distance(car.position, spot) < LIMIT / 10\n"
                "let limit = limit + 1\ncar.limit >= limit\n");
        check(!lets.error && lets.lets.size() == 3u && lets.lets[1].name == "Spot" && lets.lets[1].value == "(1, 2, 3)" &&
                      lets.lets[2].line == 5u &&
                      lets.expanded == "\n\n# limit in a comment\n"
                                       "kmh(car.speed) > (300) and distance(car.position, ((1, 2, 3))) < (300) / 10\n"
                                       "\ncar.limit >= ((300) + 1)\n",
              "let expansion: " + lets.expanded);
        check(CompileConditionScript("let limit = 2\ncar.cps >= limit").program.has_value(), "a condition with a let");
        const auto bad = CompileConditionScript("car.cps >= 1\nlet = 4");
        check(bad.error && bad.error->find("line 2") != std::string::npos, "a let without a name is refused by line");
        check(CompileConditionScript("let car = 4\ncar.cps >= car").error.has_value(), "a let named like car is refused");
        auto settings = DefaultScriptedTargetOptionSettings();
        settings["script"] = "let weight = 0.5\nmax weight * kmh(car.speed)";
        check(!ValidateScriptedTargetOptionSettings(settings, 10), "a custom target with a let");
        check(SetScriptLet("let a = 1 # one\nlet b = 2\nlet a = 3\n", "A", "7", 1, 2) ==
                      "let a = 7 # one\nlet b = 2\nlet a = 3\n",
              "a let's value replaced in its lines only");
    }
    // car.prev. for every car and wheel value: the previous tick's state
    {
        forevervalidator::experimental::PhysicsSandboxStateView previous{}, current{};
        previous.car.gear = 2;
        current.car.gear = 3;
        previous.car.wheelContact[0] = false;
        current.car.wheelContact[0] = true;
        const auto landed = CompileConditionScript(
                "car.wheels.frontleft.groundcontact = 1 and car.prev.wheels.frontleft.groundcontact = 0\n"
                "car.prev.gear < car.gear");
        check(landed.program && landed.program->Evaluate(previous, current, {}), "car.prev reads the previous tick");
        check(landed.program && !landed.program->Evaluate(current, current, {}), "car.prev on the same tick");
        check(CompileScalarExpression("car.prev.laps + car.prev.rpm").program.has_value(), "car.prev aliases");
        check(!CompileConditionScript("distance(car.prev.wheels.frontleft.geometry, (0, 0, 0)) < 1").program,
              "no previous wheel geometry");
        check(!CompileConditionScript("car.prev.prev.gear > 1").program, "no car.prev.prev");
    }
    // /* */ comments over several lines: made spaces, lines and columns kept
    {
        check(BlankBlockComments("a /* b\nc */ d \"/*x\" # /* e\nf") == "a     \n     d \"/*x\" # /* e\nf",
              "block comments blanked: " + BlankBlockComments("a /* b\nc */ d \"/*x\" # /* e\nf"));
        check(CompileConditionScript("/* car.cps >= 99\nnot a rule */ car.cps >= 0").program.has_value(),
              "a condition after a block comment");
        const auto bad = CompileConditionScript("/* one\ntwo */\ncar.cps >=");
        check(bad.error && bad.error->find("line 3") != std::string::npos, "lines counted through a block comment");
        check(CompileConditionScript("car.cps >= 0 /* never closed\ncar.cps >=").program.has_value(),
              "an unclosed block comment runs to the end");
        const ScriptLetsResult lets = ExpandScriptLets("/* let a = 1 */\nlet a = 2\ncar.cps >= a");
        check(!lets.error && lets.lets.size() == 1u && lets.lets[0].line == 2u, "a let inside a block comment is none");
        check(SetScriptLet("/*\nlet a = 1\n*/\nlet a = 2\n", "a", "5", 1, 0) == "/*\nlet a = 1\n*/\nlet a = 5\n",
              "a let inside a block comment is not set");
        auto settings = DefaultScriptedTargetOptionSettings();
        settings["script"] = "/* speed,\nnothing else */\nmax kmh(car.speed) /* km/h */";
        check(!ValidateScriptedTargetOptionSettings(settings, 10), "a custom target with block comments");
    }
    if (!okay) return 1;
    const std::string document = Reference();
    if (argc == 3 && std::string(argv[1]) == "--write-doc") {
        std::ofstream out(argv[2], std::ios::binary);
        out << document;
        return out.good() ? 0 : 1;
    }
    std::ifstream input(FOREVERTAS_SOURCE_DIR "/docs/CONDITIONS.md", std::ios::binary);
    const std::string actual{std::istreambuf_iterator<char>(input), {}};
    check(actual == document, "generated documentation is stale");
    return okay ? 0 : 1;
}
