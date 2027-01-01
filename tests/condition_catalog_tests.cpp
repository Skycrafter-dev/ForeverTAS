#include "searches/release_search_features.h"
#include "conditions/condition_catalog.h"
#include "conditions/condition_program.h"
#include "evaluators/scripted_target_evaluator.h"
#include "evaluators/distance_target_evaluator.h"
#include "numeric_locale_guard.h"
#include "mutations/replay_input_script.h"
#include "searches/search_runner.h"

#include <limits>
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
           "most 32 different ones besides the position, speeds and angles. Conditions filter "
           "eligible observations; they do not stop the simulation.\n\n"
           "Use `car.y > last_improvement.y` to accept a new score only above the last accepted "
           "score's car. The `last_improvement.` car properties read the accepted scoring frame, "
           "not the previous physics tick or the end of the run. They work with position, speeds, "
           "angles and other scalar/vector car fields; for example `last_improvement.speed` or "
           "`distance(car.position, last_improvement.position) < 3`. The base score seeds this reference "
           "at each search/restart. Lines that read these properties are omitted only while scoring "
           "that initial base; put any constraints the base must satisfy on separate lines. "
           "No eligible base means there is no reference. `last_improvement.time` remains the "
           "search-clock time of the last improvement.\n\n"
           "These car properties work with Basic bruteforce, Tree search and Adaptive escalation, "
           "on the CPU (one thread or several), CUDA and HIP, together with "
           "ordinary conditions, always/once lines and every target that takes conditions, custom "
           "targets included. Write them in an ordinary condition line: an always/once line or the "
           "text of a custom target cannot read them itself.\n\n"
           "The attempts are judged in the order of their numbers, whatever runs them: attempt 12 is compared "
           "with the last score accepted among attempts 0 to 11. The same setup and seed therefore accept the "
           "same attempts on a CPU and on a graphics card, with any number of threads or attempts at once.\n\n"
           "To keep that order, Tree search and Adaptive escalation do not build trees while the conditions "
           "read these properties. Each attempt draws its own segments to change, and the other segments stay "
           "as they are in the run it starts from. Tree search changes as many as **Segments changed, up to** says "
           "(0: all of them). Adaptive escalation changes one segment after an improvement and doubles "
           "the number each time it has made as many attempts without one as fill **Trees without improvement "
           "before widening** trees (a tree is 2 to the power of the number of segments). **Build on each new "
           "best** decides what the attempts start from: on, the last accepted run; off, the base. The settings "
           "that only shape trees or share work between threads have no effect.\n\n"
           "Searches shared across devices, rooms and groups use one shared order as well, so they accept the "
           "same attempts as one device. Their attempts run one after the other, which makes such a search "
           "slower than one on a single device; a room or group needs workers with the same version. Across "
           "devices, these properties cannot be combined "
           "with wall-clock conditions such as `time_since(last_improvement.time)`; a candidate-count "
           "rule can be used instead. In Attempts Preview every sample compares against the same base; "
           "previewed attempts do not replace the reference.\n\n"
           "An `always` or `once` condition that reads `iterations` uses each attempt's search ordinal, "
           "not the number of attempts on that device. A shared search needs matching workers that "
           "understand attempt windows. If the condition also reads wall time, select Exact physics for "
           "remote workers: the result is checked against the clock values the worker actually used, "
           "not a new local stopwatch. A GPU batch has one such time. This does not synchronize clocks "
           "across devices. A missing or excessively long worker-clock record cannot certify a result.\n\n"

           "To reach a state as early (or as late) as possible, use the Time target: "
           "it scores the first tick in its evaluation window on which every "
           "condition holds, at 10 ms tick precision. A run whose conditions never "
           "hold has no score, not a zero-time success.\n\n"
           "For multilap constraints use `car.completed_laps >= 1` (alias `car.laps`) "
           "to require the first finish passage, or the Time target with that "
           "condition to reach it as early as possible. `car.cps` counts the checkpoints "
           "taken over all laps, and every pass of the lap line and the finish as one: "
           "on a map with 2 checkpoints a lap, `car.cps = 3` is the end of the first "
           "lap, or the finish of a race with one lap.\n\n"
           "The car's angles: `car.roll` is within 90 degrees, and past vertical "
           "`car.pitch` goes on to 180 degrees while the yaw and the roll stay as they "
           "were. A car on its roof has a pitch past 90 or -90 degrees.\n\n"
           "The Properties and functions panel is always shown below both editors. "
           "It browses names as a tree: `car` opens to `car.prev`, `car.wheels` and the "
           "other car properties, so each level stays short. While you type in the "
           "editor, its search follows the word at the caret: the text before the last "
           "dot opens that branch and the rest filters it. Ctrl+Space moves focus to the "
           "results for keyboard selection. Selecting an entry replaces the word at the "
           "caret with the canonical spelling. Aliases remain valid.\n\n"
           "## The latest ticks\n\n"
           "Four functions read the ticks the run has just been through, the one being judged "
           "included. A tick is 10 ms.\n\n"
           "- `ticks_at_least(K, N, CONDITION)`: whether CONDITION held on at least K of the last "
           "N ticks (K and N from 1 to 32). Alone on a line it is a condition; in a calculation it "
           "is 1 or 0. `ticks_at_least(20, 20, car.wheels.backleft.groundcontact = 1)`: the rear "
           "left wheel has touched the ground for 0.2 s\n"
           "- `ticks_ago(N, VALUE)`: VALUE as it was N ticks ago (0 to 31). "
           "`car.speed - ticks_ago(10, car.speed) > 5`: at least 5 m/s gained in the last 0.1 s\n"
           "- `sum_ticks(N, VALUE)`: the sum of VALUE over the last N ticks (1 to 32). "
           "`sum_ticks(8, car.velocity.localpitch) * 0.01`: how far the car turned about its own "
           "sideways axis in 0.08 s, in radians; `sum_ticks(32, car.speed) / 32`: the average speed\n"
           "- `max_ticks(N, VALUE)`: the largest VALUE of the last N ticks (1 to 32). The smallest "
           "is `0 - max_ticks(N, 0 - VALUE)`\n\n"
           "They work in conditions (`always` and `once` lines too) and custom targets, on every "
           "engine: CPU, CUDA and HIP. The counts are whole numbers, written "
           "out or named by a `let`, not calculations. One of them can be inside another: "
           "`ticks_ago(5, ticks_at_least(7, 8, car.y > 10))` is what `ticks_at_least` answered 5 "
           "ticks ago, about the 8 ticks up to then, and `max_ticks(20, sum_ticks(8, car.speed))` is "
           "the largest of the last 20 ticks' sums. The inner one is worked out on every tick as if "
           "it were alone, and the outer one reads those results. `ticks_ago` of a `ticks_at_least` "
           "is a condition by itself too. Each function looks at 32 ticks at most, and one inside "
           "another looks further back: the two examples look at 13 and 27 ticks. A search can use 8 "
           "of them in its conditions and custom target together, those inside another one included, "
           "so the furthest look back is 2.48 s (8 inside each other, of 32 ticks each). They are "
           "counted as written: a `let` with one in it counts each time it is used. They can't read "
           "a `last_improvement.` value or the search's own time and attempt number. The telemetry "
           "can't use them.\n\n"
           "They have no value until the run has been through enough ticks, and a line without a "
           "value does not hold (nor does its opposite) or score. A run is followed from early "
           "enough for the conditions' reads to be ready when they are needed. A custom target's "
           "start with its time window: `ticks_ago(31, car.speed)` first has a value 0.31 s into "
           "it. They go on over the ticks the conditions refuse.\n\n"
           "## First entry into a box or shape\n\n"
           "Three functions are for custom targets only. They work on every engine: "
           "CPU, CUDA and HIP.\n\n"
           "- `entry_time(NAME)`: the race time, in seconds, at which `car.position` enters that box "
           "or shape of the map. It is worked out within the tick, as the Box or shape target does it. "
           "On a tick where the car doesn't enter, it is 0.\n"
           "- `entry_speed(NAME)`: the car's speed at that moment, in m/s; 0 on a tick where the car "
           "doesn't enter.\n"
           "- `first(CONDITION)`: 1 on the first tick of the target's time window where CONDITION "
           "holds, 0 on every other tick, before and after. It counts as one reading of the latest "
           "ticks (see above), and what it reads is of one tick too.\n\n"
           "`max first(entry_speed(box1) > 0) * entry_speed(box1)` is the speed of the first entry: a "
           "faster second entry doesn't count. A first entry on a tick the conditions refuse doesn't "
           "count, and no later one takes its place. The built-in target **Entry time + speed** is "
           "written with them.\n\n"
           "## Triggers\n\n"
           "The map's boxes, shapes and car poses (the Triggers panel) are named in "
           "conditions, custom targets and the telemetry. A name matches whatever the "
           "case of A to Z and its spaces: `box1` is \"Box 1\", `lshape` is \"L shape\". "
           "Put a name with accents or signs in quotes, as it is written: "
           "`inside(\"Départ 1\")`. A name the map doesn't have is an "
           "error (`no trigger called 'box9' on this map`). A search uses the triggers "
           "as they are when it starts: moving one later changes nothing for it.\n\n"
           "- `inside(NAME)` holds while the car's position (`car.position`) is in that "
           "box or shape at the tick being judged. A box follows its rotation, "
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
           "- `outside(NAME)` checks that the car's center is outside the named box or "
           "shape at that tick. `avoids(NAME)` checks the segment from the previous to "
           "the current center, so it catches crossings between ticks. Touching a face "
           "is a hit. These are conditions, not numeric targets; use a unique name. "
           "The Conditions panel's anti-triggers are these in an `always` window: one "
           "hit rejects the whole run. Each is one line of the condition script that "
           "ends in `# anti-trigger`, a comment when it is switched off.\n\n"
           "These use operations every engine already runs (CPU, CUDA, "
           "HIP), so they work on all of them. They take instructions from the "
           "2048 of a line or expression: about 25 for `inside` of a box and 60 for its "
           "distance; for a shape, about 10 per corner for `inside` (more when the "
           "polygon is concave) and about 100 per corner for its distance. In a custom "
           "target, a shape's distance is one instruction. A shape's corners (two for every "
           "three of them) or a box's two corners count once per line, the first time "
           "`distance` (to a shape), `entry_time` or `entry_speed` names it. "
           "A custom target searched on a graphics card (or on several devices) has 2048 "
           "instructions for all its lines together, and each line beyond the 16th takes one "
           "of them; on the CPU alone there is no such limit.\n\n"
           "## Telemetry\n\n"
           "The race view's Scripted telemetry is text with values in braces, each "
           "an expression of this language (or a comparison: 1 when it holds, else 0) "
           "on the shown run at the shown time, with an optional `:N` for N decimals "
           "(2 by default): `Speed {kmh(car.speed):1} km/h`. Names marked "
           "telemetry only come from the race view (the camera, the target's readout); "
           "a text name is written alone in its braces. Search values (conditions only) "
           "are not the run's and are refused there. `{{` and `}}` write braces.\n\n"
           "Angular rates are signed radians per second. `car.velocity.pitch`, `.yaw` and `.roll` read world X, Y and Z. `car.velocity.localpitch`, `.localyaw` and `.localroll` project that same angular speed onto the car's right, up and forward axes at the sampled tick. These are not Euler-angle derivatives or accumulated turns. The `car.prev.` forms use the previous tick's orientation as well as its angular speed.\n\n"
           "## Car to a real track trigger\n\n"
           "`distance(car, finish)` measures the posed car's collision ellipsoids against "
           "the finish. `distance(car, checkpoint)` uses the nearest ordinary checkpoint "
           "surface; `distance(car, checkpoint(2))` uses the checkpoint of map slot 2: its fixed "
           "number on the map, from 0, the one the race view shows with Checkpoint numbers on "
           "and the checkpoint targets use. It is not the second pickup or the next uncollected checkpoint. The gate uses the "
           "collision-facing triangles of the track. Overlap is 0 m; there is no value "
           "if there is no matching geometry or every matching surface faces away. "
           "This evaluates at the scored tick's pose, with its suspension and steering, "
           "rather than measuring from the car's center or along the route. Conditions and "
           "Custom can use it on CPU, CUDA and HIP searches; "
           "in a room, the workers need this feature. For example, "
           "`distance(car, finish) < 0.01` or "
           "`min abs(deg(car.yaw) - 60) + distance(car, finish)`. Existing point/vector "
           "distance syntax is unchanged.\n\n"
           "## Stunts score\n\n"
           "`car.points` is an alias for `race.stunts`, the accumulated points after the sampled "
           "tick. Use `car.points > 2` as a Condition, or `max car.points` in a Custom target. "
           "Both need a Stunts map. They work on CPU, CUDA and HIP searches; in a "
           "room, the workers need this feature. On a regular race the variable is unavailable, not zero; "
           "scripted telemetry shows `--`.\n\n"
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
                : entry.customTargetsOnly  ? "custom targets only"
                : entry.notInTelemetry     ? "conditions and custom targets"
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
    {
        using namespace release_search;
        const auto allEnginesRefuse = [&](SearchRequest request, const char *notice) {
            for (const PhysicsBackend backend : {PhysicsBackend::Reference, PhysicsBackend::OptimizedCpu,
                                                PhysicsBackend::MultiThreadedCpu, PhysicsBackend::Cuda, PhysicsBackend::Hip}) {
                request.backend = backend;
                bool refused = false;
                try {
                    SearchRunControl bound;
                    bound.iterationLimit = 0u;
                    static_cast<void>(RunSearch(request, &bound));
                } catch (const std::invalid_argument &error) {
                    refused = std::string_view(error.what()) == notice;
                }
                check(refused, "held feature refused before creating any search or device");
            }
        };
        const auto script = [&](const char *expr, const char *notice) {
            SearchRequest request{"unused", "unused"};
            request.condition = CompileConditionScript(expr).program;
            check(request.condition.has_value(), "held expressions still parse unchanged");
            allEnginesRefuse(request, notice);
            check(std::string_view(HeldScriptFeature(expr) ? HeldScriptFeature(expr) : "") == notice,
                  "held expression has the same pre-map notice");
        };
        const auto custom = [&](const char *text, const char *notice) {
            SearchRequest request{"unused", "unused"};
            request.evaluationTarget = {kScriptedTargetEvaluationId, DefaultScriptedTargetOptionSettings()};
            request.evaluationTarget.settings["script"] = text;
            allEnginesRefuse(request, notice);
        };
        if (!kLastImprovementCar) script("car.y > last_improvement.y", kLastCarNotice);
        if (!kStuntExpressions) {
            script("always 0.01-0.03: race.stunts > 1", kStuntNotice);
            custom("max car.points", kStuntNotice);
        }
        if (!release_search::kCarTriggerDistance) {
            script("distance ( car, checkpoint(1)) < 2", kCarTriggerNotice);
            custom("min distance(car, finish)", kCarTriggerNotice);
        }
        check(!HeldScriptFeature("# max car.points\n/* distance(car, finish) */\ninside(\"last_improvement.y\")"),
              "comments and quoted names are not held expression terms");
        check(!HeldScriptFeature("time_since(last_improvement.time) > 2 // car.points"),
              "the existing last improvement time has not been hidden");
        check(!HeldScriptFeature("distance(car.position, finish) > 2"),
              "ordinary vector distance has not been hidden");
    }
    {
        using namespace forevervalidator::experimental;
        PhysicsSandboxSceneView scene{};
        PhysicsSandboxEllipsoid body{};
        body.radii = {2.0f, 1.0f, 1.0f};
        body.rotationW = 1.0f;
        scene.carEllipsoids.push_back(body);
        body.radii.x = 3.0f;
        scene.otherCars.emplace_back().carEllipsoids.push_back(body);
        const auto gate = [&](float x, PhysicsSandboxCheckpointTriggerRole role, std::uint32_t slot) {
            PhysicsSandboxCheckpointTrigger t;
            t.role = role;
            t.checkpointSlot = slot;
            t.triangles.push_back({{x,-20.0f,-20.0f}, {x,-20.0f,20.0f}, {x,20.0f,-20.0f}});
            scene.checkpointTriggers.push_back(std::move(t));
        };
        gate(10.0f, PhysicsSandboxCheckpointTriggerRole::Finish, 0u);
        gate(6.0f, PhysicsSandboxCheckpointTriggerRole::Checkpoint, 0u);
        gate(12.0f, PhysicsSandboxCheckpointTriggerRole::Checkpoint, 1u);
        const auto geometry = CarTriggerDistances::Prepare(scene);
        PhysicsSandboxStateView state{};
        state.car.rotationW = 1.0f;
        const auto score = [&](const std::string &word) -> std::optional<double> {
            auto expr = CompileScalarExpression(word);
            if (!expr.program) return std::nullopt;
            expr.program->BindCarTriggerDistances(geometry);
            return expr.program->Evaluate(state, state, {});
        };
        const auto near = [](std::optional<double> value,double expected) {
            return value && std::abs(*value-expected)<1e-5;
        };
        check(near(score("distance(car, finish)"),8.0), "finish distance is measured from an ellipsoid, not the car's center");
        check(near(score("distance(car, checkpoint)"),4.0) &&
              near(score("distance(car, checkpoint(1))"),10.0),
              "the nearest checkpoint and map slot 1, the second one, are different");
        state.car.rotationY = state.car.rotationW = 0.7071067811865475f;
        check(near(score("distance(car, finish)"),9.0), "rotating the car changes the collision gap");
        state.car.rotationY = 0.0f;
        state.car.rotationW = 1.0f;
        state.carScale = {0.5f, 0.5f, 0.5f};
        check(near(score("distance(car, finish)"),9.0),
              "a car that a TMUnlimiter map made half as large reaches half as far");
        state.carScale = {0.5f, 1.0f, 1.0f};
        check(near(score("distance(car, finish)"),9.0),
              "a car made half as long along one axis reaches half as far there");
        state.carScale = {1.0f, 1.0f, 0.5f};
        check(near(score("distance(car, finish)"),8.0),
              "and as far as before along the others");
        state.carScale = {-1.0f, -1.0f, -1.0f};
        check(near(score("distance(car, finish)"),8.0),
              "a mirrored car is as large as before");
        state.carScale = {1.0f, 1.0f, 1.0f};
        state.carNumber = 1u;
        check(near(score("distance(car, finish)"),7.0),
              "another car that a TMUnlimiter map put in place is measured by its own shapes");
        state.carNumber = 0u;
        state.carScale = {1.0f, 1.0f, 1.0f};
        PhysicsSandboxBlockMotion motion;
        motion.keys.push_back({1000u, {4.0f, 0.0f, 0.0f}, {}});
        motion.wave = 3u;   // (steadily to the key, then again from the start)
        auto moving = scene;
        moving.blockMotions.push_back(motion);
        moving.checkpointTriggers.front().blockMotion = 0;
        const auto movingGates = CarTriggerDistances::Prepare(moving);
        state.blockClockMs = 500u;
        check(near(movingGates->Measure(CarTriggerDistances::kFinish, state), 10.0) &&
              near(movingGates->Measure(0, state), 4.0) && near(score("distance(car, finish)"),8.0),
              "a finish that moves is measured where it is at the time");
        state.blockClockMs = 0u;
        state.car.position.x = 7.999f;
        auto rule = CompileConditionScript("distance(car, finish) < 0.01");
        check(rule.program && !rule.program->Evaluate(state,state,{}),
              "an unbound geometry condition is unavailable");
        if (rule.program) {
            rule.program->BindCarTriggerDistances(geometry);
            check(rule.program->Evaluate(state,state,{}), "near contact satisfies a 0.01 m condition");
        }
        check(near(score("distance(car, finish) + 60 - deg(car.yaw)"),60.001),
              "the collision gap combines with the car's yaw in one scalar");
        state.car.position.x = 11.0f;
        check(!score("distance(car, finish)"), "a one-sided finish cannot report a fake zero from behind");
        bool missing = false;
        try {
            static_cast<void>(score("distance(car, checkpoint(9))"));
        } catch (const std::invalid_argument &error) {
            missing = std::string(error.what()).find("checkpoint(9)") != std::string::npos;
        }
        check(missing, "a missing map slot reports the requested checkpoint");
        for (const char *bad : {"distance(car, checkpoint(-1))","distance(car, checkpoint(2.5))",
                                "distance(car, checkpoint(1024))","distance(car, dynamic)","distance(car, finish(1))"})
            check(!CompileScalarExpression(bad).program, bad);
        auto wheel = body;
        wheel.radii = {0.5f,0.5f,0.5f};
        scene.carEllipsoids.push_back(wheel);
        scene.carWheelShapes[0] = 1;
        const auto movable = CarTriggerDistances::Prepare(scene);
        state.car.position.x = 7.5f;
        state.wheelShapes[0].radii = {0.5f,0.5f,0.5f};
        state.wheelShapes[0].onBody.translation = {1.998f,0.0f,0.0f};
        state.wheelShapes[0].onBody.basisX = {1.0f,0.0f,0.0f};
        state.wheelShapes[0].onBody.basisY = {0.0f,1.0f,0.0f};
        state.wheelShapes[0].onBody.basisZ = {0.0f,0.0f,1.0f};
        check(near(movable->Measure(CarTriggerDistances::kFinish,state),0.002),
              "use the actual moving tire, not the at-rest collision model");
        state.wheelShapes[0].onBody.translation.x = 2.01f;
        check(near(movable->Measure(CarTriggerDistances::kFinish,state),0.0),
              "the real tire overlapping the gate has zero gap");
        auto telemetry = CompileTelemetryExpression("distance(car, finish)", {});
        if (telemetry.program) telemetry.program->BindCarTriggerDistances(movable, false);
        check(telemetry.program && near(telemetry.program->Evaluate(state,state,{}),0.0),
              "scripted telemetry uses the same geometry as scoring");
        SearchRequest exact{"unused","unused"};
        exact.condition = rule.program;
        check(!CarTriggerDistanceSearchRestriction(exact), "local exact CPU can measure the loaded collision geometry");
        // The group route classifies the request; RemoteHub gates the actual peer before dispatch.
        check(!CarTriggerDistanceSearchRestriction(exact, true) && RequestUsesExtendedSearchFamily(exact),
              "a group collision-distance condition requires extended-family routing");
        exact.condition.reset();
        check(!RequestUsesExtendedSearchFamily(exact),
              "dropping the collision-distance condition restores ordinary routing");
        exact.evaluationTarget.id = kScriptedTargetEvaluationId;
        exact.evaluationTarget.settings = DefaultScriptedTargetOptionSettings();
        exact.evaluationTarget.settings["script"] = "min (deg(car.yaw) - 60) + distance(car, finish)";
        check(!ValidateScriptedTargetOptionSettings(exact.evaluationTarget.settings,10) &&
              !CarTriggerDistanceSearchRestriction(exact),
              "native shape distance composes with yaw on a local search");
    }
    {
        using forevervalidator::experimental::PhysicsSandboxStateView;
        PhysicsSandboxStateView previous{}, current{};
        previous.stuntsScore = 99u;
        current.timeMs = 20u;
        current.stuntsScore = 3u;
        const auto rule = CompileConditionScript("car.points > 2 and race.stunts = 3");
        const auto window = CompileConditionScript("let limit = 2\nonce 0.01-0.03: race.stunts > limit");
        const auto telemetry = CompileTelemetryExpression("race.stunts", {});
        const auto scalar = CompileScalarExpression("car.points + 1");
        check(rule.program && rule.program->UsesStuntPoints() && rule.program->Evaluate(previous, current, {}),
              "condition reads the current accepted points, not previous points");
        check(telemetry.program && telemetry.program->Evaluate(previous, current, {}) == 3.0 &&
              scalar.program && scalar.program->Evaluate(previous, current, {}) == 4.0,
              "telemetry and scalar objectives read the same native value");
        if (window.program) {
            ConditionWindowState progress;
            check(window.program->UsesStuntPoints() && window.program->Tick(previous, current, {}, progress) &&
                  window.program->Met(progress), "a window may depend on Stunts score");
        } else {
            check(false, "compile a Stunts score window");
        }
        const auto zero = CompileConditionScript("car.points = 0");
        const auto notZero = CompileConditionScript("car.points != 0");
        current.stuntsScore = 0u;
        check(zero.program && zero.program->Evaluate(previous, current, {}), "real zero points is available");
        current.stuntsScore.reset();
        check(zero.program && !zero.program->Evaluate(previous, current, {}) &&
              notZero.program && !notZero.program->Evaluate(previous, current, {}) &&
              telemetry.program && !telemetry.program->Evaluate(previous, current, {}),
              "non-Stunts has no points, distinct from zero and not accepted by !=");
        SearchRequest exact{"unused","unused"};
        exact.condition = rule.program;
        for (PhysicsBackend backend : {PhysicsBackend::Reference, PhysicsBackend::OptimizedCpu,
                                       PhysicsBackend::MultiThreadedCpu}) {
            exact.backend = backend;
            check(!StuntPointsSearchRestriction(exact), "local exact CPU routes can read the total");
        }
        const auto shouldReject = [&](const SearchRequest &req, bool group = false) {
            return StuntPointsSearchRestriction(req, group) != nullptr;
        };
        check(!shouldReject(exact, true) && RequestUsesStuntPoints(exact) &&
              RequestUsesExtendedSearchFamily(exact),
              "a group Stunts condition is routable only as an extended-family request");
        exact.backend = PhysicsBackend::Cuda;
        check(!shouldReject(exact), "CUDA uses the exact device's Stunts total");
        exact.backend = PhysicsBackend::Hip;
        check(!shouldReject(exact), "HIP uses the exact device's Stunts total");
        exact.condition.reset();
        exact.remoteDevice = "remote";
        exact.backend = PhysicsBackend::Reference;
        exact.evaluationTarget.id = kScriptedTargetEvaluationId;
        exact.evaluationTarget.settings = DefaultScriptedTargetOptionSettings();
        exact.evaluationTarget.settings["script"] = "max car.points";
        check(!shouldReject(exact) && RequestUsesStuntPoints(exact) && RequestUsesExtendedSearchFamily(exact),
              "a remote Stunts custom score requires extended-family routing even without a condition");
        const auto gpuTarget = BuildCudaScriptedTargetEvaluator(exact.evaluationTarget.settings, 10u);
        check(gpuTarget.objectives.size() == 1u &&
              UsesStuntPoints(gpuTarget.objectives.front().instructions),
              "device custom-target compiler preserves the typed Stunts opcode");
        exact.evaluationTarget.settings["script"] = "max car.speed";
        check(!RequestUsesStuntPoints(exact) && !RequestUsesExtendedSearchFamily(exact),
              "a remote worker id alone does not classify an ordinary custom score as extended");
    }
    {
        using forevervalidator::experimental::PhysicsSandboxStateView;
        PhysicsSandboxStateView previous{},current{};
        // A 120-degree turn about the car's right axis, and a previous -90-degree roll.
        current.car.rotationX=0.8660254037844387f;
        current.car.rotationW=0.5f;
        previous.car.rotationZ=-0.7071067811865475f;
        previous.car.rotationW=0.7071067811865475f;
        const auto angle = [&](const std::string &text) {
            const auto expr = CompileScalarExpression(text);
            return expr.program ? expr.program->Evaluate(previous,current,{}) : std::optional<double>{};
        };
        // near vertical, the angles as the GPU computes them (from products in double)
        for (int i = 0; i < 2000; ++i) {
            const double half = 0.7853981633974483 + (i - 1000) * 1e-6;
            const float x = static_cast<float>(std::sin(half) * 0.8), y = static_cast<float>(std::sin(half) * 0.6);
            const float z = static_cast<float>(-std::cos(half) * 0.6), w = static_cast<float>(std::cos(half) * 0.8);
            const double sine = 2.0 * (static_cast<double>(w) * x - static_cast<double>(y) * z);
            const double pitch = std::abs(sine) >= 1.0 ? std::copysign(1.5707963267948966, sine) : std::asin(sine);
            const double yaw = std::atan2(2.0 * (static_cast<double>(w) * y + static_cast<double>(x) * z),
                                          1.0 - 2.0 * (static_cast<double>(x) * x + static_cast<double>(y) * y));
            const auto read = CarAnglesFromRotation(x, y, z, w);
            // (the other set of angles, of a car upside down)
            const bool over = 1.0 - 2.0 * (static_cast<double>(x) * x + static_cast<double>(z) * z) < 0.0;
            const double halfTurn = 3.14159265358979323846;
            const double wantedPitch = over ? std::copysign(halfTurn, sine) - pitch : pitch;
            const double wantedYaw = over ? yaw - std::copysign(halfTurn, yaw) : yaw;
            if (std::abs(read.pitch - wantedPitch) > 1e-9 || std::abs(read.yaw - wantedYaw) > 1e-6) {
                check(false, "a nearly vertical car's angles differ from the GPU's");
                break;
            }
        }
        const auto legacy=angle("deg(car.pitch)");
        const auto roll=angle("deg(car.prev.roll)");
        check(legacy && std::abs(*legacy-120.0)<0.001 && roll && std::abs(*roll+90.0)<0.001,
              "the car's current pitch and previous roll");
        // A car that goes over its nose: turned to `yaw`, leaning by `lean`,
        // its pitch counts from -179 to 179 while yaw and roll stay.
        for (const double yaw : {-100.0, 35.0}) {
            for (const double lean : {-60.0, 0.0, 20.0}) {
                for (int pitch = -179; pitch <= 179; ++pitch) {
                    const double half = 3.14159265358979323846 / 360.0;
                    const double cy = std::cos(yaw * half), sy = std::sin(yaw * half);
                    const double cp = std::cos(pitch * half), sp = std::sin(pitch * half);
                    const double cr = std::cos(lean * half), sr = std::sin(lean * half);
                    const auto read = CarAnglesFromRotation(
                            static_cast<float>(cy * sp * cr + sy * cp * sr), static_cast<float>(sy * cp * cr - cy * sp * sr),
                            static_cast<float>(cy * cp * sr - sy * sp * cr), static_cast<float>(cy * cp * cr + sy * sp * sr));
                    const double degrees = 180.0 / 3.14159265358979323846;
                    // (at 90 degrees yaw and roll are one turn: only the pitch is read)
                    const bool vertical = std::abs(std::abs(pitch) - 90) < 1;
                    if (std::abs(read.pitch * degrees - pitch) > (vertical ? 0.05 : 0.01) ||
                        (!vertical && (std::abs(read.yaw * degrees - yaw) > 0.01 || std::abs(read.roll * degrees - lean) > 0.01))) {
                        check(false, "a car going over its nose: yaw " + std::to_string(yaw) + ", pitch " + std::to_string(pitch) +
                              ", roll " + std::to_string(lean) + " read as " + std::to_string(read.yaw * degrees) + ", " +
                              std::to_string(read.pitch * degrees) + ", " + std::to_string(read.roll * degrees));
                        break;
                    }
                }
            }
        }
        // 2 checkpoints a lap: car.cps = 3 is the end of the first lap
        {
            PhysicsSandboxStateView lapStart{}, lapEnd{};
            lapStart.checkpointsCollected = 2u;
            lapEnd.checkpointsCollected = 2u;
            lapEnd.completedLaps = 1u;
            const auto cps = CompileScalarExpression("car.cps");
            check(cps.program && cps.program->Evaluate(lapStart, lapStart, {}) == 2.0 &&
                  cps.program->Evaluate(lapStart, lapEnd, {}) == 3.0, "a pass of the lap line is a checkpoint of car.cps");
        }
        for (const char *name : {"car.tmi.yaw","car.prev.tmi.roll","last_improvement.tmi.pitch"})
            check(!CompileConditionScript(std::string(name)+" > 0").program, std::string(name)+" is not a name");
    }
    {
        using namespace forevervalidator::experimental;
        PhysicsSandboxStateView previous{}, current{};
        // Exact representable quaternion: body X, Y, Z respectively point
        // along world Y, Z, X. The other sample is a half-turn about Z.
        current.car.rotationX = current.car.rotationY = current.car.rotationZ = current.car.rotationW = 0.5f;
        current.car.angularSpeed = {2,3,5};
        current.body.basisX={0,1,0}; current.body.basisY={0,0,1}; current.body.basisZ={1,0,0};
        previous.car.rotationZ = 1; previous.car.rotationW = 0;
        previous.body.basisX={-1,0,0}; previous.body.basisY={0,-1,0}; previous.body.basisZ={0,0,1};
        previous.car.angularSpeed = {-7,11,13};
        auto raw = CompileConditionScript(
                "car.velocity.localpitch = 3 and car.velocity.localyaw = 5 and car.velocity.localroll = 2\n"
                "car.prev.velocity.localpitch = 7 and car.prev.velocity.localyaw = -11 and car.prev.velocity.localroll = 13\n"
                "car.velocity.pitch = 2 and car.prev.velocity.pitch = -7");
        check(raw.program && raw.program->Evaluate(previous,current,{}), "body-axis projection preserves sign, basis, units and legacy world fields");
        current.car.rotationX = current.car.rotationY = current.car.rotationZ = current.car.rotationW = -0.5f;
        check(raw.program && raw.program->Evaluate(previous,current,{}), "quaternion sign cannot flip a body spin");
        auto last = CompileConditionScript("last_improvement.velocity.localyaw = 5 and last_improvement.velocity.localroll = 2");
        if (last.program) {
            const auto snapshots = last.program->ReadLastImprovementState(current);
            check(snapshots.size()==1 && snapshots[0].source==PhysicsSandboxCudaConditionValue::BodyAngularVelocity &&
                  snapshots[0].value.vector && snapshots[0].value.x==3 && snapshots[0].value.y==5 && snapshots[0].value.z==2,
                  "accepted components share a single native body-space vector");
        } else check(false, "accepted body-rate condition compiles");
        SearchRequest r{"packs","replay"}; r.evaluationTarget = {kScriptedTargetEvaluationId, DefaultScriptedTargetOptionSettings()};
        r.evaluationTarget.settings["script"]="max car.prev.velocity.localpitch";
        check(RequestUsesBodyAngularVelocity(r) && RequestUsesExtendedSearchFamily(r), "custom body source requires extended transport");
        const auto device=BuildCudaScriptedTargetEvaluator(r.evaluationTarget.settings, 10);
        check(!device.objectives.empty() && UsesBodyAngularVelocity(device.objectives.front().instructions),
              "the device's custom IR carries a body source, not a legacy angular read");
        r.evaluationTarget.settings["script"]="max car.velocity.pitch";
        check(!RequestUsesBodyAngularVelocity(r), "old world component does not require the new ABI");
        r.condition=CompileConditionScript("once 0-1: car.velocity.localroll > 0").program;
        check(r.condition && RequestUsesBodyAngularVelocity(r), "window-only body read requires its capability");
    }
    for (const auto &entry : ConditionSymbols()) {
        auto spellings = entry.aliases;
        spellings.push_back(entry.name);
        for (const auto &name : spellings) {
            check(names.insert(name).second, name + " is duplicated");
            if (entry.constant) {
                // a name for a number: the same program as the number itself
                const std::string wheel = "car.wheels.frontleft.surface = ";
                const auto named = CompileConditionScript(wheel + name);
                const auto number = CompileConditionScript(wheel + std::to_string(static_cast<int>(*entry.constant)));
                bool same = named.program && number.program &&
                            named.program->cuda.instructions.size() == number.program->cuda.instructions.size();
                for (std::size_t i = 0; same && i < named.program->cuda.instructions.size(); ++i) {
                    const auto &a = named.program->cuda.instructions[i], &b = number.program->cuda.instructions[i];
                    same = a.opcode == b.opcode && a.value == b.value && a.x == b.x;
                }
                check(same, name + " is not its number");
                check(CompileScalarExpression(name).program && CompileTelemetryExpression(name, {}).program, name + " in a target or the telemetry");
                continue;
            }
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
            if (entry.lastImprovement) {
                check(!scalar.program && !CompileConditionScript("always 0-1: " + expression + " >= 0").program,
                      name + " is unavailable outside ordinary Conditions lines");
                const auto compiled = CompileConditionScript(expression + " >= 0");
                check(compiled.program && compiled.program->UsesLastImprovementState(), name + " uses the host reference");
            } else if (entry.stuntPoints) {
                check(scalar.program && UsesStuntPoints(scalar.program->instructions), name + " reads the local Stunts score");
            } else {
                check(scalar.program && scalar.program->instructions.front().value == entry.value &&
                              scalar.program->instructions.front().x == entry.component, name);
            }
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
            if (entry.customTargetsOnly) {
                check(CompileScalarExpression(expression, {}, triggers, true).program.has_value(), expression);
                check(!CompileScalarExpression(expression, {}, triggers).program &&
                      !CompileConditionScript(expression + " >= 0", variables, triggers).program &&
                      !CompileTelemetryExpression(expression, {}, triggers).program, expression + " outside a custom target");
                auto settings = DefaultScriptedTargetOptionSettings();
                settings["script"] = "max " + expression;
                settings["triggers"] = EncodeConditionTriggers(triggers);
                check(!ValidateScriptedTargetOptionSettings(settings, 10), expression + " context");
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
        for (const std::string range : {"2..4.5", "2.0..4.5", "2 .. 4.5", "2-4.5", "2.-4.5"}) {
            const auto windowed = CompileConditionScript("always " + range + ": car.y > 0");
            check(windowed.program && windowed.program->cuda.windows.size() == 1u &&
                          windowed.program->cuda.windows[0].fromMs == 2000 &&
                          windowed.program->cuda.windows[0].toMs == 4500,
                  "always " + range);
        }
        check(!CompileConditionScript("always ..4: car.y > 0").program, "a window without a start");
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
            if (!compiled.program) {
                check(false, expression + ": " + compiled.error.value_or("no program"));
                continue;
            }
            const double value = compiled.program->Evaluate(state, state, {}).value_or(
                    std::numeric_limits<double>::quiet_NaN());
            check(std::abs(value - expected) < 1e-6,
                  expression + ": " + std::to_string(value));
        }
        const auto missing = CompileScalarExpression("distance(car.wheels.backright.geometry, (0,0,0))");
        check(missing.program && !missing.program->Evaluate(state, state, {}), "a wheel without a shape has no distance");
        std::vector<ConditionTrigger> triggers(1);
        triggers[0].name = "box1";
        check(!CompileConditionScript("distance(car.wheels.frontleft.geometry, box1) < 1", {}, triggers).program,
              "a wheel's geometry measures to points only");
        check(!CompileConditionScript("car.wheels.frontleft.geometry > 1").program, "a wheel's geometry alone");
    }
    // A trigger's name as the Triggers panel gives it for conditions always
    // reads as that trigger, whatever its letters.
    {
        const std::pair<const char *, const char *> names[] = {
                {"Box 1", "box1"}, {"L shape", "lshape"}, {"Départ 1", "\"Départ 1\""}, {"Étape", "\"Étape\""},
                {"Старт", "\"Старт\""}, {"Cut #2", "\"Cut #2\""}, {"2 boxes", "\"2 boxes\""},
                {"a-b", "\"a-b\""}};
        for (const auto &[name, said] : names) {
            std::vector<ConditionTrigger> triggers(2);
            triggers[0].name = "Other";
            triggers[1].name = name;
            for (ConditionTrigger &trigger : triggers) trigger.sizeX = trigger.sizeY = trigger.sizeZ = 1.0;
            check(ConditionTriggerName(name) == said, std::string(name) + " is said " + ConditionTriggerName(name));
            for (const std::string &script : {"inside(" + ConditionTriggerName(name) + ")",
                                             "distance(car.position, " + ConditionTriggerName(name) + ") < 5"}) {
                const auto compiled = CompileConditionScript(script, {}, triggers);
                check(compiled.program.has_value(), script + ": " + compiled.error.value_or(""));
            }
        }
        std::vector<ConditionTrigger> triggers(1);
        triggers[0].name = "Départ 1";
        triggers[0].sizeX = triggers[0].sizeY = triggers[0].sizeZ = 1.0;
        check(CompileConditionScript("inside(départ1)", {}, triggers).program.has_value(), "an accented name unquoted");
        check(CompileConditionScript("inside(arrivée)", {}, triggers).error.value_or("").find("'arrivée'") !=
                      std::string::npos,
              "an unknown accented name is not said whole");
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
        // lets that hold the ones above them twice: refused by line, not
        // expanded to terabytes; a long but reasonable script is read
        {
            std::string doubling = "let a0 = 1\n";
            for (int i = 1; i <= 60; ++i) {
                const std::string last = "a" + std::to_string(i - 1);
                doubling += "let a" + std::to_string(i) + " = " + last + "+" + last + "\n";
            }
            const auto expanded = ExpandScriptLets(doubling + "car.cps >= a60");
            check(expanded.error && expanded.error->find("line ") == 0u && expanded.expanded.empty(),
                  "doubling lets are refused");
            check(CompileConditionScript(doubling + "car.cps >= a60").error.has_value(), "doubling lets in conditions");
            auto settings = DefaultScriptedTargetOptionSettings();
            settings["script"] = doubling + "max a60 * car.speed";
            check(ValidateScriptedTargetOptionSettings(settings, 10).has_value(), "doubling lets in a custom target");
            std::string many = "let a = 1\n";
            for (int i = 0; i < 900; ++i) many += "car.cps >= a\n";
            check(CompileConditionScript(many.substr(0, 16000)).error.value_or("").find("too long together") ==
                          std::string::npos, "an ordinary script's lets have room");
        }
        // a let as a target's value, as a number there
        {
            forevervalidator::experimental::PhysicsSandboxStateView state{};
            state.car.position.y = 290.0f;
            auto settings = DefaultScriptedTargetOptionSettings();
            const auto score = [&](const std::string &script) {
                settings["script"] = script;
                settings["minTimeMs"] = "0";
                settings["maxTimeMs"] = "0";
                if (ValidateScriptedTargetOptionSettings(settings, 10)) return std::nan("");
                const auto sample = CreateScriptedTargetEvaluator(settings, 10)->CreateSession()->Observe(state, state);
                return sample ? sample->score : std::nan("");
            };
            const double number = score("target 300 car.position.y");
            check(std::isfinite(number), "a target with a number");
            for (const std::string script : {
                         "let goal = 300\ntarget goal car.position.y", "let goal = 100 * 3\ntarget goal car.position.y",
                         "let goal = 0 - 300\ntarget (0 - goal) car.position.y",
                         "let part = 100\nlet goal = part\ntarget goal*3 car.position.y"})
                check(score(script) == number, script);
            for (const std::string script : {
                         "let goal = car.speed\ntarget goal car.position.y", "target (300 car.position.y",
                         "let goal = 300\ntarget goal", "target car.speed car.position.y"})
                check(std::isnan(score(script)), script + " is refused");
        }
        // an expression without a value on some ticks is still one; a
        // constant without a value has none on any
        auto partial = DefaultScriptedTargetOptionSettings();
        for (const std::string script : {"max sqrt(car.position.y - 10)", "min sqrt(car.speed - 50)"}) {
            partial["script"] = script;
            const auto error = ValidateScriptedTargetOptionSettings(partial, 10);
            check(!error, script + ": " + error.value_or(""));
        }
        partial["script"] = "max sqrt(0 - 1)";
        check(ValidateScriptedTargetOptionSettings(partial, 10).has_value(), "a constant without a value is refused");
        {
            forevervalidator::experimental::PhysicsSandboxStateView low{}, high{};
            high.car.position.y = 14.0f;
            const auto root = CompileScalarExpression("sqrt(car.position.y - 10)");
            check(root.program && !root.program->Evaluate(low, low, {}) &&
                          root.program->Evaluate(high, high, {}) == std::optional<double>(2.0),
                  "sqrt has a value only on the ticks where it is defined");
        }
        // a let vector where distance() takes one, and lets inside a literal
        {
            forevervalidator::experimental::PhysicsSandboxStateView state{};
            state.car.position = {1.0f, 2.0f, 7.0f};
            for (const std::string script : {
                         "let spot = (1, 2, 3)\ndistance(car.position, spot) = 4",
                         "let spot = (1, 2, 3)\ndistance(spot, car.position) = 4",
                         "let spot = (1, 2, 3)\nlet there = spot\ndistance(car.position, there) = 4",
                         "let here = car.position\ndistance(here, (1, 2, 3)) = 4",
                         "let height = 2\ndistance(car.position, (1, height, 3)) = 4",
                         "let first = 1\nlet spot = (first, 2, 3)\ndistance(car.position, spot) = 4"}) {
                const auto compiled = CompileConditionScript(script);
                check(compiled.program && compiled.program->Evaluate(state, state, {}),
                      script + ": " + compiled.error.value_or("read wrong"));
            }
            for (const std::string script : {
                         "distance(car.position, (1, 2)) < 1", "distance(car.position, ()) < 1",
                         "distance(car.position, ((1, 2, 3)) < 1", "distance(car.position, (car.speed)) < 1"})
                check(CompileConditionScript(script).error.has_value(), script + " is no vector");
            check(CompileConditionScript("distance(car.position, " + std::string(5000, '(') + "1, 2, 3" +
                                         std::string(5000, ')') + ") < 1").error.has_value(),
                  "a vector in thousands of parentheses is refused");
        }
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
    {
        std::ifstream manual(FOREVERTAS_SOURCE_DIR "/help/manual/targets.md", std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(manual), {}};
        const auto example = text.find("## Blend several measures");
        const auto fence = text.find("```text", example);
        const auto end = text.find("```", fence == std::string::npos ? fence : fence + 7);
        check(fence != std::string::npos && end != std::string::npos, "custom weighted score example exists");
        if (fence != std::string::npos && end != std::string::npos) {
            using forevervalidator::experimental::PhysicsSandboxStateView;
            ConditionTrigger box;
            box.name = "Box 1";
            box.sizeX = box.sizeY = box.sizeZ = 2.0;
            auto options = DefaultScriptedTargetOptionSettings();
            const auto script = text.substr(fence + 7, end - (fence + 7));
            options["triggers"] = EncodeConditionTriggers({box});
            PhysicsSandboxStateView nearSlow{};
            nearSlow.timeMs = 1500u;
            nearSlow.car.linearSpeed.z = 10.0f;
            auto fartherFast = nearSlow;
            fartherFast.car.position.x = 3.0f;
            fartherFast.car.linearSpeed.z = 30.0f;
            const auto samples = [&](const std::string &weight) {
                options["script"] = SetScriptLet(script, "speed_weight", weight);
                const auto evaluator = CreateScriptedTargetEvaluator(options, 10u);
                const auto observe = [&](const PhysicsSandboxStateView &state) {
                    auto prior = state;
                    prior.timeMs -= 10u;
                    const auto score = evaluator->CreateSession()->Observe(prior, state);
                    check(score && score->metricValues.size() == 1u, "weighted template scores both measures at one tick");
                    return score && score->metricValues.size() == 1u ? score->metricValues.front() : std::nan("");
                };
                return std::pair{observe(nearSlow), observe(fartherFast)};
            };
            const auto distancePriority = samples("0.25");
            const auto speedPriority = samples("0.80");
            check(std::abs(distancePriority.first + 0.125) < 1e-6 &&
                  std::abs(distancePriority.second - 1.125) < 1e-6 &&
                  std::abs(speedPriority.first + 0.4) < 1e-6 &&
                  std::abs(speedPriority.second + 0.8) < 1e-6,
                  "weighted slider changes which native candidate wins");
            std::cout << "Weighted recipe (near/slow vs farther/fast): w=.25 "
                      << distancePriority.first << " vs " << distancePriority.second
                      << "; w=.80 " << speedPriority.first << " vs " << speedPriority.second << std::endl;
        }
    }
    {
        // Compile the example users actually copy, not a second hand-written copy.
        std::ifstream manual(FOREVERTAS_SOURCE_DIR "/help/manual/targets.md", std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(manual), {}};
        const auto example = text.find("### Pose and movement together");
        const auto fence = text.find("```text", example);
        const auto end = text.find("```", fence == std::string::npos ? fence : fence + 7);
        check(fence != std::string::npos && end != std::string::npos, "pose + movement manual example exists");
        if (fence != std::string::npos && end != std::string::npos) {
            using forevervalidator::experimental::PhysicsSandboxStateView;
            ConditionTrigger pose;
            pose.kind = ConditionTrigger::Kind::Pose;
            pose.name = "Pose 1";
            pose.x = 1.0; pose.y = 2.0; pose.z = 3.0;
            auto options = DefaultScriptedTargetOptionSettings();
            options["script"] = text.substr(fence + 7, end - (fence + 7));
            options["triggers"] = EncodeConditionTriggers({pose});
            const auto error = ValidateScriptedTargetOptionSettings(options, 10u);
            check(!error, "pose + movement example compiles" + (error ? ": " + *error : std::string{}));
            if (!error) {
                const auto evaluator = CreateScriptedTargetEvaluator(options, 10u);
                PhysicsSandboxStateView aligned{};
                aligned.timeMs = 1500u;
                aligned.car.position = {1, 2, 3};
                aligned.car.rotationW = 1.0f;
                aligned.car.linearSpeed.z = 10.0f;
                auto fast = aligned;
                fast.car.linearSpeed.z = 100.0f;
                auto wrong = aligned;
                wrong.car.linearSpeed.z = -10.0f;
                auto displaced = aligned;
                displaced.car.position.x += 2.0f;
                auto rotated = aligned;
                rotated.car.rotationY = 0.7071067811865475f;
                rotated.car.rotationW = 0.7071067811865475f;
                const auto score = [&](const PhysicsSandboxStateView &state) {
                    auto prior = state;
                    prior.timeMs -= 10u;
                    const auto result = evaluator->CreateSession()->Observe(prior, state);
                    check(result && result->metricValues.size() == 1u, "pose + movement uses one finite same-tick metric");
                    return result && result->metricValues.size() == 1u
                            ? result->metricValues.front() : std::nan("");
                };
                const auto ideal = score(aligned);
                check(std::abs(ideal) < 1e-6 && std::abs(score(fast) - ideal) < 1e-6 &&
                      std::abs(score(wrong) - 0.6) < 1e-6 &&
                      std::abs(score(displaced) - 1.4) < 1e-6 && score(rotated) > ideal,
                      "pose recipe distinguishes Euler pose and travel direction, not magnitude");
                std::cout << "Pose/motion manual recipe: forward 10 and 100 m/s both " << ideal
                          << ", reverse " << score(wrong) << ", 2 m away " << score(displaced)
                          << ", quarter-turn " << score(rotated) << std::endl;
            }
        }
    }
    {
        using forevervalidator::experimental::PhysicsSandboxStateView;
        PhysicsSandboxStateView previous{}, current{}, accepted{};
        previous.car.position.y = 99.0f;
        accepted.car.position = {0.0f, 20.0f, 0.0f};
        accepted.car.linearSpeed = {3.0f, 4.0f, 0.0f};
        accepted.car.gear = 2;
        current.car.position = {0.0f, 21.0f, 0.0f};
        current.car.gear = 3;
        const auto rule = CompileConditionScript(
                "car.y > last_improvement.y and car.gear > last_improvement.gear\n"
                "distance(car.pos, last_improvement.pos) <= 1\n"
                "last_improvement.speed = 5 and last_improvement.time = 17\n"
                "car.cps >= 1");
        check(rule.program && rule.program->UsesLastImprovementState(), "accepted scoring snapshot syntax");
        if (rule.program) {
            ConditionExecutionContext at;
            at.lastImprovementState = &accepted;
            at.lastImprovementTimeSeconds = 17.0;
            check(!rule.program->Evaluate(previous, current, at), "independent guard is still mandatory");
            current.checkpointsCollected = 1u;
            check(rule.program->Evaluate(previous, current, at), "reference is neither previous tick nor wall clock");
            check(!rule.program->Evaluate(previous, current, {}), "missing reference fails closed");
            current.car.position.y = 20.0f;
            check(!rule.program->Evaluate(previous, current, at), "equal height is not higher");
            at.seedLastImprovement = true;
            at.lastImprovementState = nullptr;
            check(rule.program->Evaluate(previous, current, at), "base bypasses reference lines only");
            current.checkpointsCollected = 0u;
            check(!rule.program->Evaluate(previous, current, at), "base still obeys independent rules");
            using Field = forevervalidator::experimental::PhysicsSandboxCudaConditionValue;
            const auto reads = rule.program->LastImprovementReads();
            check(reads == std::vector<Field>{Field::Position, Field::Gear, Field::Speed},
                  "ordered native reads deduplicate a vector and its component");
            const std::vector<NativeConditionReading> acceptedReads{
                    {Field::Position, {0.0, 20.0, 0.0, true}},
                    {Field::Gear, {2.0}}, {Field::Speed, {5.0}}};
            const auto ordinary = rule.program->BakeLastImprovementReferences(&acceptedReads);
            const auto baseline = rule.program->BakeLastImprovementReferences(nullptr);
            check(ordinary.has_value() && baseline.has_value(), "both condition forms bake");
            if (ordinary && baseline) {
                ConditionProgram competitive, seed;
                competitive.cuda = *ordinary;
                seed.cuda = *baseline;
                check(!competitive.UsesLastImprovementState() && !seed.UsesLastImprovementState(),
                      "native programs contain no host-only reference opcodes");
                ConditionExecutionContext native;
                native.lastImprovementTimeSeconds = 17.0;
                check(!seed.Evaluate(previous, current, native), "seed preserves independent rule");
                current.checkpointsCollected = 1u;
                check(seed.Evaluate(previous, current, native), "seed skips only a dependent line");
                check(!competitive.Evaluate(previous, current, native), "native component stays strict");
                current.car.position.y = 21.0f;
                check(competitive.Evaluate(previous, current, native), "native vector and scalar values bind");
                native.lastImprovementTimeSeconds = 18.0;
                check(!competitive.Evaluate(previous, current, native), "ordinary clock field stays dynamic");
                native.lastImprovementTimeSeconds = 17.0;
                native.lastImprovementNativeReadings =
                        std::make_shared<const std::vector<NativeConditionReading>>(acceptedReads);
                check(rule.program->Evaluate(previous, current, native),
                      "exact verification sees the engine's immutable accepted values");
            }
            auto malformed = acceptedReads;
            std::swap(malformed[0], malformed[1]);
            check(!rule.program->BakeLastImprovementReferences(&malformed), "misordered native readings refused");
            malformed = acceptedReads;
            malformed.pop_back();
            check(!rule.program->BakeLastImprovementReferences(&malformed), "missing native reading refused");
            ConditionExecutionContext incomplete;
            incomplete.lastImprovementState = &accepted;
            incomplete.lastImprovementNativeReadings =
                    std::make_shared<const std::vector<NativeConditionReading>>(malformed);
            check(!rule.program->Evaluate(previous, current, incomplete),
                  "an incomplete native snapshot never reads a stale reference");
            malformed = acceptedReads;
            malformed[0].value.vector = false;
            check(!rule.program->BakeLastImprovementReferences(&malformed), "missing native vector refused");
            malformed = acceptedReads;
            malformed[2].value.x = std::numeric_limits<double>::quiet_NaN();
            check(!rule.program->BakeLastImprovementReferences(&malformed), "unavailable native scalar refused");

        }
        check(!CompileConditionScript("let last_improvement = 5\ncar.y > last_improvement").program,
              "last improvement namespace is reserved");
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
    if (argc >= 4 && std::string(argv[1]) == "--stunt-maps") {
        SearchRequest ordinary{argv[2], argv[3]};
        ordinary.backend = PhysicsBackend::OptimizedCpu;
        ordinary.simulationHorizonMs = 1000u;
        ordinary.evaluationTarget.id = kScriptedTargetEvaluationId;
        ordinary.evaluationTarget.settings = DefaultScriptedTargetOptionSettings();
        ordinary.evaluationTarget.settings["script"] = "max car.points";
        ordinary.evaluationTarget.settings["maxTimeMs"] = "1000";
        bool refused = false;
        try {
            static_cast<void>(EvaluateBaseline(ordinary));
        } catch (const std::invalid_argument &error) {
            refused = std::string_view(error.what()).find(release_search::kStuntExpressions
                    ? "not a Stunts map" : release_search::kStuntNotice) != std::string::npos;
        }
        check(refused, "native non-Stunts replay refuses instead of returning a fake zero");
        if (release_search::kStuntExpressions && argc == 6) {
            SearchRequest stunts{argv[2], argv[4]};
            stunts.backend = PhysicsBackend::OptimizedCpu;
            stunts.simulationHorizonMs = static_cast<std::uint32_t>(std::stoul(argv[5]));
            stunts.evaluationTarget.id = kScriptedTargetEvaluationId;
            stunts.evaluationTarget.settings = DefaultScriptedTargetOptionSettings();
            stunts.evaluationTarget.settings["script"] = "max car.points";
            stunts.evaluationTarget.settings["maxTimeMs"] = argv[5];
            const auto script = ParseInputScript(ExtractReplayInputScript(argv[2], argv[4]));
            check(static_cast<bool>(script), "native Stunts replay inputs parsed");
            if (script) {
                stunts.baseInputCommands = script.commands;
                stunts.condition = CompileConditionScript("car.points > 2").program;
                const auto result = EvaluateBaseline(stunts);
                check(result && result->bestScore > 2.0, "native Stunts replay qualified with its real points");
                if (result) std::cout << "Stunts objective scored " << result->bestScore
                                      << " at " << result->bestEvaluationTimeMs << " ms\n";
            }
        }
        return okay ? 0 : 1;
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
