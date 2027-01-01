# Condition and Custom-Target Reference

Generated from the parser's symbol catalog. Regenerate with `forevertas-condition-catalog-tests --write-doc docs/CONDITIONS.md`.

## Setup and Preflight

ForeverTAS runs standalone against a readable installed TMUF Packs directory and a replay or Challenge.Gbx. No in-game plugin is required for local search. The scenario supplies the map, not the control script. An empty base script is valid and means no scripted controls; File > Extract inputs from replay imports replay controls. Exported scripts are text; applying them in a game is a separate workflow and may require an external tool.

Start remains disabled while the validation message identifies invalid paths, script syntax, horizon, target/pass windows, conditions, or an unavailable backend. Correct that message and recheck. Device/runtime errors discovered during loading are reported separately. Choose CPU Reference or CPU Optimized when a GPU route is unavailable; this is not an automatic fallback.

## Syntax

Conditions use one boolean expression per line; all non-comment lines must hold. Comparisons are `> < >= <= = == !=` (`=` and `==` are equivalent). Combine comparisons with `AND`/`&&` and `OR`/`||`; AND binds more tightly than OR, and parentheses override precedence. Arithmetic is `+ - * /` with parentheses and binds more tightly than comparisons. Names are case-insensitive. Vectors are accepted by `distance`; vector literals contain three numbers, e.g. `(0, 0, 0)`. Boolean fields are numeric 0 or 1. Invalid expressions produce a line/column diagnostic.

`#` and `//` start comments outside double-quoted external variable names, including inline comments. Quoted names may escape quotes and backslashes with a backslash. Comment-only conditions impose no constraint. Each condition script or individual custom-target expression is limited to 16,384 source bytes, 64 nesting levels, 2048 instructions, and 32 stacked values. Arithmetic and comparisons require scalars; use `distance` for vectors.

`let NAME = VALUE` names a value (a number, a vector or any expression, which may use names defined above it) in conditions and custom targets: the lines below read `NAME` as `(VALUE)`, and a later `let` of the same name replaces it from there on. Example: `let limit = 300` then `kmh(car.speed) > limit`. Saved targets and conditions show some of their lets as inputs. A let can't take a name the scripts already use (`car`, `race`, `min`...).

Custom targets use `min EXPRESSION`, `max EXPRESSION`, or `target VALUE EXPRESSION`, one per line. Search-clock values are not car-state objectives and are rejected there. `car.prev.` reads any car or wheel value as the previous tick left it (`car.prev.wheels.frontleft.groundcontact`, `car.prev.gear`), not another candidate's; a search on a graphics card reads at most 32 different ones besides the position, speeds and angles. Conditions filter eligible observations; they do not stop the simulation.

Use `car.y > last_improvement.y` to accept a new score only above the last accepted score's car. The `last_improvement.` car properties read the accepted scoring frame, not the previous physics tick or the end of the run. They work with position, speeds, angles and other scalar/vector car fields; for example `last_improvement.speed` or `distance(car.position, last_improvement.position) < 3`. The base score seeds this reference at each search/restart. Lines that read these properties are omitted only while scoring that initial base; put any constraints the base must satisfy on separate lines. No eligible base means there is no reference. `last_improvement.time` remains the search-clock time of the last improvement.

These car properties work with Basic bruteforce, Tree search and Adaptive escalation, on the CPU (one thread or several), CUDA and HIP, together with ordinary conditions, always/once lines and every target that takes conditions, custom targets included. Write them in an ordinary condition line: an always/once line or the text of a custom target cannot read them itself.

The attempts are judged in the order of their numbers, whatever runs them: attempt 12 is compared with the last score accepted among attempts 0 to 11. The same setup and seed therefore accept the same attempts on a CPU and on a graphics card, with any number of threads or attempts at once.

To keep that order, Tree search and Adaptive escalation do not build trees while the conditions read these properties. Each attempt draws its own segments to change, and the other segments stay as they are in the run it starts from. Tree search changes as many as **Segments changed, up to** says (0: all of them). Adaptive escalation changes one segment after an improvement and doubles the number each time it has made as many attempts without one as fill **Trees without improvement before widening** trees (a tree is 2 to the power of the number of segments). **Build on each new best** decides what the attempts start from: on, the last accepted run; off, the base. The settings that only shape trees or share work between threads have no effect.

Searches shared across devices, rooms and groups use one shared order as well, so they accept the same attempts as one device. Their attempts run one after the other, which makes such a search slower than one on a single device; a room or group needs workers with the same version. Across devices, these properties cannot be combined with wall-clock conditions such as `time_since(last_improvement.time)`; a candidate-count rule can be used instead. In Attempts Preview every sample compares against the same base; previewed attempts do not replace the reference.

An `always` or `once` condition that reads `iterations` uses each attempt's search ordinal, not the number of attempts on that device. A shared search needs matching workers that understand attempt windows. If the condition also reads wall time, select Exact physics for remote workers: the result is checked against the clock values the worker actually used, not a new local stopwatch. A GPU batch has one such time. This does not synchronize clocks across devices. A missing or excessively long worker-clock record cannot certify a result.

To reach a state as early (or as late) as possible, use the Time target: it scores the first tick in its evaluation window on which every condition holds, at 10 ms tick precision. A run whose conditions never hold has no score, not a zero-time success.

For multilap constraints use `car.completed_laps >= 1` (alias `car.laps`) to require the first finish passage, or the Time target with that condition to reach it as early as possible. `car.cps` counts the checkpoints taken over all laps, and every pass of the lap line and the finish as one: on a map with 2 checkpoints a lap, `car.cps = 3` is the end of the first lap, or the finish of a race with one lap.

The car's angles: `car.roll` is within 90 degrees, and past vertical `car.pitch` goes on to 180 degrees while the yaw and the roll stay as they were. A car on its roof has a pitch past 90 or -90 degrees.

The Properties and functions panel is always shown below both editors. It browses names as a tree: `car` opens to `car.prev`, `car.wheels` and the other car properties, so each level stays short. While you type in the editor, its search follows the word at the caret: the text before the last dot opens that branch and the rest filters it. Ctrl+Space moves focus to the results for keyboard selection. Selecting an entry replaces the word at the caret with the canonical spelling. Aliases remain valid.

## The latest ticks

Four functions read the ticks the run has just been through, the one being judged included. A tick is 10 ms.

- `ticks_at_least(K, N, CONDITION)`: whether CONDITION held on at least K of the last N ticks (K and N from 1 to 32). Alone on a line it is a condition; in a calculation it is 1 or 0. `ticks_at_least(20, 20, car.wheels.backleft.groundcontact = 1)`: the rear left wheel has touched the ground for 0.2 s
- `ticks_ago(N, VALUE)`: VALUE as it was N ticks ago (0 to 31). `car.speed - ticks_ago(10, car.speed) > 5`: at least 5 m/s gained in the last 0.1 s
- `sum_ticks(N, VALUE)`: the sum of VALUE over the last N ticks (1 to 32). `sum_ticks(8, car.velocity.localpitch) * 0.01`: how far the car turned about its own sideways axis in 0.08 s, in radians; `sum_ticks(32, car.speed) / 32`: the average speed
- `max_ticks(N, VALUE)`: the largest VALUE of the last N ticks (1 to 32). The smallest is `0 - max_ticks(N, 0 - VALUE)`

They work in conditions (`always` and `once` lines too) and custom targets, on every engine: CPU, CUDA and HIP. The counts are whole numbers, written out or named by a `let`, not calculations. One of them can be inside another: `ticks_ago(5, ticks_at_least(7, 8, car.y > 10))` is what `ticks_at_least` answered 5 ticks ago, about the 8 ticks up to then, and `max_ticks(20, sum_ticks(8, car.speed))` is the largest of the last 20 ticks' sums. The inner one is worked out on every tick as if it were alone, and the outer one reads those results. `ticks_ago` of a `ticks_at_least` is a condition by itself too. Each function looks at 32 ticks at most, and one inside another looks further back: the two examples look at 13 and 27 ticks. A search can use 8 of them in its conditions and custom target together, those inside another one included, so the furthest look back is 2.48 s (8 inside each other, of 32 ticks each). They are counted as written: a `let` with one in it counts each time it is used. They can't read a `last_improvement.` value or the search's own time and attempt number. The telemetry can't use them.

They have no value until the run has been through enough ticks, and a line without a value does not hold (nor does its opposite) or score. A run is followed from early enough for the conditions' reads to be ready when they are needed. A custom target's start with its time window: `ticks_ago(31, car.speed)` first has a value 0.31 s into it. They go on over the ticks the conditions refuse.

## First entry into a box or shape

Three functions are for custom targets only. They work on every engine: CPU, CUDA and HIP.

- `entry_time(NAME)`: the race time, in seconds, at which `car.position` enters that box or shape of the map. It is worked out within the tick, as the Box or shape target does it. On a tick where the car doesn't enter, it is 0.
- `entry_speed(NAME)`: the car's speed at that moment, in m/s; 0 on a tick where the car doesn't enter.
- `first(CONDITION)`: 1 on the first tick of the target's time window where CONDITION holds, 0 on every other tick, before and after. It counts as one reading of the latest ticks (see above), and what it reads is of one tick too.

`max first(entry_speed(box1) > 0) * entry_speed(box1)` is the speed of the first entry: a faster second entry doesn't count. A first entry on a tick the conditions refuse doesn't count, and no later one takes its place. The built-in target **Entry time + speed** is written with them.

## Triggers

The map's boxes, shapes and car poses (the Triggers panel) are named in conditions, custom targets and the telemetry. A name matches whatever the case of A to Z and its spaces: `box1` is "Box 1", `lshape` is "L shape". Put a name with accents or signs in quotes, as it is written: `inside("Départ 1")`. A name the map doesn't have is an error (`no trigger called 'box9' on this map`). A search uses the triggers as they are when it starts: moving one later changes nothing for it.

- `inside(NAME)` holds while the car's position (`car.position`) is in that box or shape at the tick being judged. A box follows its rotation, its faces included. A shape is its polygon on its plane, from its origin up to its depth along the plane's normal, edges and faces included. A car pose has no inside: `inside(pose1)` is an error. It is a condition by itself, combined with `and`, `or` and brackets like a comparison, not a number (`inside(box1) = 1` is an error): `inside(box1) and kmh(car.speed) > 300`. In the telemetry, `{inside(box1)}` shows 1 or 0. Custom targets can't use it; use the distance there.
- `distance(POINT, NAME)` is the distance in metres from POINT to the trigger: to the nearest point of a box or shape (0 inside it), to a car pose's position. POINT is `car.position`, `car.prev.position` or a point `(x, y, z)` (any vector for a car pose). Conditions (`distance(car.position, shape1) < 2`), custom targets (`min distance(car.position, box1)`) and the telemetry can use it.

- `outside(NAME)` checks that the car's center is outside the named box or shape at that tick. `avoids(NAME)` checks the segment from the previous to the current center, so it catches crossings between ticks. Touching a face is a hit. These are conditions, not numeric targets; use a unique name. The Conditions panel's anti-triggers are these in an `always` window: one hit rejects the whole run. Each is one line of the condition script that ends in `# anti-trigger`, a comment when it is switched off.

These use operations every engine already runs (CPU, CUDA, HIP), so they work on all of them. They take instructions from the 2048 of a line or expression: about 25 for `inside` of a box and 60 for its distance; for a shape, about 10 per corner for `inside` (more when the polygon is concave) and about 100 per corner for its distance. In a custom target, a shape's distance is one instruction. A shape's corners (two for every three of them) or a box's two corners count once per line, the first time `distance` (to a shape), `entry_time` or `entry_speed` names it. A custom target searched on a graphics card (or on several devices) has 2048 instructions for all its lines together, and each line beyond the 16th takes one of them; on the CPU alone there is no such limit.

## Telemetry

The race view's Scripted telemetry is text with values in braces, each an expression of this language (or a comparison: 1 when it holds, else 0) on the shown run at the shown time, with an optional `:N` for N decimals (2 by default): `Speed {kmh(car.speed):1} km/h`. Names marked telemetry only come from the race view (the camera, the target's readout); a text name is written alone in its braces. Search values (conditions only) are not the run's and are refused there. `{{` and `}}` write braces.

Angular rates are signed radians per second. `car.velocity.pitch`, `.yaw` and `.roll` read world X, Y and Z. `car.velocity.localpitch`, `.localyaw` and `.localroll` project that same angular speed onto the car's right, up and forward axes at the sampled tick. These are not Euler-angle derivatives or accumulated turns. The `car.prev.` forms use the previous tick's orientation as well as its angular speed.

## Car to a real track trigger

`distance(car, finish)` measures the posed car's collision ellipsoids against the finish. `distance(car, checkpoint)` uses the nearest ordinary checkpoint surface; `distance(car, checkpoint(2))` uses the checkpoint of map slot 2: its fixed number on the map, from 0, the one the race view shows with Checkpoint numbers on and the checkpoint targets use. It is not the second pickup or the next uncollected checkpoint. The gate uses the collision-facing triangles of the track. Overlap is 0 m; there is no value if there is no matching geometry or every matching surface faces away. This evaluates at the scored tick's pose, with its suspension and steering, rather than measuring from the car's center or along the route. Conditions and Custom can use it on CPU, CUDA and HIP searches; in a room, the workers need this feature. For example, `distance(car, finish) < 0.01` or `min abs(deg(car.yaw) - 60) + distance(car, finish)`. Existing point/vector distance syntax is unchanged.

## Stunts score

`car.points` is an alias for `race.stunts`, the accumulated points after the sampled tick. Use `car.points > 2` as a Condition, or `max car.points` in a Custom target. Both need a Stunts map. They work on CPU, CUDA and HIP searches; in a room, the workers need this feature. On a regular race the variable is unavailable, not zero; scripted telemetry shows `--`.

## Symbols

| Name | Aliases | Type | Units | Context | Meaning |
| --- | --- | --- | --- | --- | --- |
| `car.position` | `car.pos` | vector | m | conditions, custom targets and telemetry | Current tick: world position |
| `car.velocity` | `car.vel` | vector | m/s | conditions, custom targets and telemetry | Current tick: world velocity |
| `car.localvelocity` | `car.localvel` | vector | m/s | conditions, custom targets and telemetry | Current tick: car-local velocity |
| `car.position.x` | `car.x` | scalar | m | conditions, custom targets and telemetry | Current tick: world position component |
| `car.velocity.x` | `car.vel.x` | scalar | m/s | conditions, custom targets and telemetry | Current tick: world velocity component |
| `car.localvelocity.x` | `car.localvel.x` | scalar | m/s | conditions, custom targets and telemetry | Current tick: car-local velocity component |
| `car.velocity.pitch` | `car.vel.pitch` | scalar | rad/s | conditions, custom targets and telemetry | Current tick: world angular velocity component |
| `car.position.y` | `car.y` | scalar | m | conditions, custom targets and telemetry | Current tick: world position component |
| `car.velocity.y` | `car.vel.y` | scalar | m/s | conditions, custom targets and telemetry | Current tick: world velocity component |
| `car.localvelocity.y` | `car.localvel.y` | scalar | m/s | conditions, custom targets and telemetry | Current tick: car-local velocity component |
| `car.velocity.yaw` | `car.vel.yaw` | scalar | rad/s | conditions, custom targets and telemetry | Current tick: world angular velocity component |
| `car.position.z` | `car.z` | scalar | m | conditions, custom targets and telemetry | Current tick: world position component |
| `car.velocity.z` | `car.vel.z` | scalar | m/s | conditions, custom targets and telemetry | Current tick: world velocity component |
| `car.localvelocity.z` | `car.localvel.z` | scalar | m/s | conditions, custom targets and telemetry | Current tick: car-local velocity component |
| `car.velocity.roll` | `car.vel.roll` | scalar | rad/s | conditions, custom targets and telemetry | Current tick: world angular velocity component |
| `car.speed` |  | scalar | m/s | conditions, custom targets and telemetry | Current tick: world velocity magnitude |
| `car.localspeed` |  | scalar | m/s | conditions, custom targets and telemetry | Current tick: car-local velocity magnitude |
| `car.yaw` | `car.rotation.yaw` | scalar | rad | conditions, custom targets and telemetry | Current tick: yaw angle, -180 to 180 degrees |
| `car.pitch` | `car.rotation.pitch` | scalar | rad | conditions, custom targets and telemetry | Current tick: pitch angle, -180 to 180 degrees: past vertical it goes on |
| `car.roll` | `car.rotation.roll` | scalar | rad | conditions, custom targets and telemetry | Current tick: roll angle, -90 to 90 degrees; upside down, the pitch is past 90 or -90 |
| `car.prev.position` | `car.prev.pos` | vector | m | conditions, custom targets and telemetry | Previous tick: world position |
| `car.prev.velocity` | `car.prev.vel` | vector | m/s | conditions, custom targets and telemetry | Previous tick: world velocity |
| `car.prev.localvelocity` | `car.prev.localvel` | vector | m/s | conditions, custom targets and telemetry | Previous tick: car-local velocity |
| `car.prev.position.x` | `car.prev.x` | scalar | m | conditions, custom targets and telemetry | Previous tick: world position component |
| `car.prev.velocity.x` | `car.prev.vel.x` | scalar | m/s | conditions, custom targets and telemetry | Previous tick: world velocity component |
| `car.prev.localvelocity.x` | `car.prev.localvel.x` | scalar | m/s | conditions, custom targets and telemetry | Previous tick: car-local velocity component |
| `car.prev.velocity.pitch` | `car.prev.vel.pitch` | scalar | rad/s | conditions, custom targets and telemetry | Previous tick: world angular velocity component |
| `car.prev.position.y` | `car.prev.y` | scalar | m | conditions, custom targets and telemetry | Previous tick: world position component |
| `car.prev.velocity.y` | `car.prev.vel.y` | scalar | m/s | conditions, custom targets and telemetry | Previous tick: world velocity component |
| `car.prev.localvelocity.y` | `car.prev.localvel.y` | scalar | m/s | conditions, custom targets and telemetry | Previous tick: car-local velocity component |
| `car.prev.velocity.yaw` | `car.prev.vel.yaw` | scalar | rad/s | conditions, custom targets and telemetry | Previous tick: world angular velocity component |
| `car.prev.position.z` | `car.prev.z` | scalar | m | conditions, custom targets and telemetry | Previous tick: world position component |
| `car.prev.velocity.z` | `car.prev.vel.z` | scalar | m/s | conditions, custom targets and telemetry | Previous tick: world velocity component |
| `car.prev.localvelocity.z` | `car.prev.localvel.z` | scalar | m/s | conditions, custom targets and telemetry | Previous tick: car-local velocity component |
| `car.prev.velocity.roll` | `car.prev.vel.roll` | scalar | rad/s | conditions, custom targets and telemetry | Previous tick: world angular velocity component |
| `car.prev.speed` |  | scalar | m/s | conditions, custom targets and telemetry | Previous tick: world velocity magnitude |
| `car.prev.localspeed` |  | scalar | m/s | conditions, custom targets and telemetry | Previous tick: car-local velocity magnitude |
| `car.prev.yaw` | `car.prev.rotation.yaw` | scalar | rad | conditions, custom targets and telemetry | Previous tick: yaw angle, -180 to 180 degrees |
| `car.prev.pitch` | `car.prev.rotation.pitch` | scalar | rad | conditions, custom targets and telemetry | Previous tick: pitch angle, -180 to 180 degrees: past vertical it goes on |
| `car.prev.roll` | `car.prev.rotation.roll` | scalar | rad | conditions, custom targets and telemetry | Previous tick: roll angle, -90 to 90 degrees; upside down, the pitch is past 90 or -90 |
| `car.freewheel` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Free-wheeling flag |
| `car.lateralcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Lateral-contact flag |
| `car.sliding` | `car.is_sliding`, `car.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Car sliding flag |
| `car.gear` |  | integer | gear index | conditions, custom targets and telemetry | Current gear |
| `car.rpm` |  | scalar | native engine value | conditions, custom targets and telemetry | Engine RPM telemetry |
| `car.turning_rate` | `car.tr` | scalar | native engine value | conditions, custom targets and telemetry | Turning-rate telemetry |
| `car.turbo_type` | `car.tt` | integer | engine enum | conditions, custom targets and telemetry | Boost: 0 none, 1 a booster, 2 a roulette booster (its strength drawn at contact); 0 again when the boost ends |
| `car.turbo_boost_factor` | `car.tbf` | scalar | factor | conditions, custom targets and telemetry | The boost's multiplier: the booster's strength, or the roulette's draw; it keeps its last value once the boost ends, so read it while car.turbo_type is not 0 |
| `car.burnout` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Burnout flag: spinning, donut or fading out |
| `car.burnout_phase` |  | integer | 0..3 | conditions, custom targets and telemetry | Burnout phase: 0 none, 1 spinning, 2 donut, 3 fading out |
| `car.cps` |  | integer | checkpoints | conditions, custom targets and telemetry | Checkpoints taken, over all laps; every pass of the lap line and the finish counts as one (with 2 checkpoints a lap, 3 is the first lap or the finish) |
| `car.completed_laps` | `car.laps` | integer | laps | conditions, custom targets and telemetry | Completed laps, the finish included |
| `input.steer` |  | scalar | -65536..65536 | conditions, custom targets and telemetry | The tick's steering as the car takes it, in script units (left negative) |
| `input.accelerate` |  | scalar | 0..1 | conditions, custom targets and telemetry | The tick's acceleration as the car takes it |
| `input.brake` |  | scalar | 0..1 | conditions, custom targets and telemetry | The tick's braking as the car takes it |
| `race.time` |  | scalar | s | conditions, custom targets and telemetry | Race time of the tick (0.01 is the first tick) |
| `map.cps` |  | integer | checkpoints | conditions, custom targets and telemetry | Checkpoints in one lap of the map, not counting the finish |
| `map.laps` |  | integer | laps | conditions, custom targets and telemetry | Laps the race needs to finish |
| `iterations` |  | integer | attempts | conditions only | Search iteration counter |
| `last_improvement.time` |  | scalar | wall-clock s | conditions only | Search clock at last improvement; use time_since for elapsed time |
| `last_restart.time` |  | scalar | wall-clock s | conditions only | Search clock at last restart; not simulation time |
| `car.wheels.frontleft.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel ground contact |
| `car.wheels.frontleft.is_sliding` | `car.wheels.frontleft.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel sliding flag |
| `car.wheels.frontleft.surface` |  | integer | surface | conditions, custom targets and telemetry | The surface the wheel touches, one of the surface. names; 65535 without contact |
| `car.wheels.frontleft.geometry` |  | geometry | m | conditions, custom targets and telemetry | Wheel collision shape: distance(car.wheels.frontleft.geometry, (x, y, z)) measures to its surface (below 0 inside) |
| `car.wheels.frontright.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel ground contact |
| `car.wheels.frontright.is_sliding` | `car.wheels.frontright.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel sliding flag |
| `car.wheels.frontright.surface` |  | integer | surface | conditions, custom targets and telemetry | The surface the wheel touches, one of the surface. names; 65535 without contact |
| `car.wheels.frontright.geometry` |  | geometry | m | conditions, custom targets and telemetry | Wheel collision shape: distance(car.wheels.frontright.geometry, (x, y, z)) measures to its surface (below 0 inside) |
| `car.wheels.backleft.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel ground contact |
| `car.wheels.backleft.is_sliding` | `car.wheels.backleft.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel sliding flag |
| `car.wheels.backleft.surface` |  | integer | surface | conditions, custom targets and telemetry | The surface the wheel touches, one of the surface. names; 65535 without contact |
| `car.wheels.backleft.geometry` |  | geometry | m | conditions, custom targets and telemetry | Wheel collision shape: distance(car.wheels.backleft.geometry, (x, y, z)) measures to its surface (below 0 inside) |
| `car.wheels.backright.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel ground contact |
| `car.wheels.backright.is_sliding` | `car.wheels.backright.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel sliding flag |
| `car.wheels.backright.surface` |  | integer | surface | conditions, custom targets and telemetry | The surface the wheel touches, one of the surface. names; 65535 without contact |
| `car.wheels.backright.geometry` |  | geometry | m | conditions, custom targets and telemetry | Wheel collision shape: distance(car.wheels.backright.geometry, (x, y, z)) measures to its surface (below 0 inside) |
| `car.prev.freewheel` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Free-wheeling flag |
| `car.prev.lateralcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Lateral-contact flag |
| `car.prev.sliding` | `car.prev.is_sliding`, `car.prev.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Car sliding flag |
| `car.prev.gear` |  | integer | gear index | conditions, custom targets and telemetry | Previous tick: Current gear |
| `car.prev.rpm` |  | scalar | native engine value | conditions, custom targets and telemetry | Previous tick: Engine RPM telemetry |
| `car.prev.turning_rate` | `car.prev.tr` | scalar | native engine value | conditions, custom targets and telemetry | Previous tick: Turning-rate telemetry |
| `car.prev.turbo_type` | `car.prev.tt` | integer | engine enum | conditions, custom targets and telemetry | Previous tick: Boost: 0 none, 1 a booster, 2 a roulette booster (its strength drawn at contact); 0 again when the boost ends |
| `car.prev.turbo_boost_factor` | `car.prev.tbf` | scalar | factor | conditions, custom targets and telemetry | Previous tick: The boost's multiplier: the booster's strength, or the roulette's draw; it keeps its last value once the boost ends, so read it while car.turbo_type is not 0 |
| `car.prev.burnout` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Burnout flag: spinning, donut or fading out |
| `car.prev.burnout_phase` |  | integer | 0..3 | conditions, custom targets and telemetry | Previous tick: Burnout phase: 0 none, 1 spinning, 2 donut, 3 fading out |
| `car.prev.cps` |  | integer | checkpoints | conditions, custom targets and telemetry | Previous tick: Checkpoints taken, over all laps; every pass of the lap line and the finish counts as one (with 2 checkpoints a lap, 3 is the first lap or the finish) |
| `car.prev.completed_laps` | `car.prev.laps` | integer | laps | conditions, custom targets and telemetry | Previous tick: Completed laps, the finish included |
| `car.prev.wheels.frontleft.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel ground contact |
| `car.prev.wheels.frontleft.is_sliding` | `car.prev.wheels.frontleft.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel sliding flag |
| `car.prev.wheels.frontleft.surface` |  | integer | surface | conditions, custom targets and telemetry | Previous tick: The surface the wheel touches, one of the surface. names; 65535 without contact |
| `car.prev.wheels.frontright.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel ground contact |
| `car.prev.wheels.frontright.is_sliding` | `car.prev.wheels.frontright.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel sliding flag |
| `car.prev.wheels.frontright.surface` |  | integer | surface | conditions, custom targets and telemetry | Previous tick: The surface the wheel touches, one of the surface. names; 65535 without contact |
| `car.prev.wheels.backleft.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel ground contact |
| `car.prev.wheels.backleft.is_sliding` | `car.prev.wheels.backleft.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel sliding flag |
| `car.prev.wheels.backleft.surface` |  | integer | surface | conditions, custom targets and telemetry | Previous tick: The surface the wheel touches, one of the surface. names; 65535 without contact |
| `car.prev.wheels.backright.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel ground contact |
| `car.prev.wheels.backright.is_sliding` | `car.prev.wheels.backright.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel sliding flag |
| `car.prev.wheels.backright.surface` |  | integer | surface | conditions, custom targets and telemetry | Previous tick: The surface the wheel touches, one of the surface. names; 65535 without contact |
| `car.velocity.localpitch` |  | scalar | rad/s | conditions, custom targets and telemetry | Current tick: signed spin about car-local X axis |
| `car.velocity.localyaw` |  | scalar | rad/s | conditions, custom targets and telemetry | Current tick: signed spin about car-local Y axis |
| `car.velocity.localroll` |  | scalar | rad/s | conditions, custom targets and telemetry | Current tick: signed spin about car-local Z axis |
| `car.prev.velocity.localpitch` |  | scalar | rad/s | conditions, custom targets and telemetry | Previous tick: signed spin about car-local X axis |
| `car.prev.velocity.localyaw` |  | scalar | rad/s | conditions, custom targets and telemetry | Previous tick: signed spin about car-local Y axis |
| `car.prev.velocity.localroll` |  | scalar | rad/s | conditions, custom targets and telemetry | Previous tick: signed spin about car-local Z axis |
| `last_improvement.position` | `last_improvement.pos` | vector | m | conditions only | Last accepted score (base score first): world position |
| `last_improvement.velocity` | `last_improvement.vel` | vector | m/s | conditions only | Last accepted score (base score first): world velocity |
| `last_improvement.localvelocity` | `last_improvement.localvel` | vector | m/s | conditions only | Last accepted score (base score first): car-local velocity |
| `last_improvement.position.x` | `last_improvement.x` | scalar | m | conditions only | Last accepted score (base score first): world position component |
| `last_improvement.velocity.x` | `last_improvement.vel.x` | scalar | m/s | conditions only | Last accepted score (base score first): world velocity component |
| `last_improvement.localvelocity.x` | `last_improvement.localvel.x` | scalar | m/s | conditions only | Last accepted score (base score first): car-local velocity component |
| `last_improvement.velocity.pitch` | `last_improvement.vel.pitch` | scalar | rad/s | conditions only | Last accepted score (base score first): world angular velocity component |
| `last_improvement.position.y` | `last_improvement.y` | scalar | m | conditions only | Last accepted score (base score first): world position component |
| `last_improvement.velocity.y` | `last_improvement.vel.y` | scalar | m/s | conditions only | Last accepted score (base score first): world velocity component |
| `last_improvement.localvelocity.y` | `last_improvement.localvel.y` | scalar | m/s | conditions only | Last accepted score (base score first): car-local velocity component |
| `last_improvement.velocity.yaw` | `last_improvement.vel.yaw` | scalar | rad/s | conditions only | Last accepted score (base score first): world angular velocity component |
| `last_improvement.position.z` | `last_improvement.z` | scalar | m | conditions only | Last accepted score (base score first): world position component |
| `last_improvement.velocity.z` | `last_improvement.vel.z` | scalar | m/s | conditions only | Last accepted score (base score first): world velocity component |
| `last_improvement.localvelocity.z` | `last_improvement.localvel.z` | scalar | m/s | conditions only | Last accepted score (base score first): car-local velocity component |
| `last_improvement.velocity.roll` | `last_improvement.vel.roll` | scalar | rad/s | conditions only | Last accepted score (base score first): world angular velocity component |
| `last_improvement.speed` |  | scalar | m/s | conditions only | Last accepted score (base score first): world velocity magnitude |
| `last_improvement.localspeed` |  | scalar | m/s | conditions only | Last accepted score (base score first): car-local velocity magnitude |
| `last_improvement.yaw` | `last_improvement.rotation.yaw` | scalar | rad | conditions only | Last accepted score (base score first): yaw angle, -180 to 180 degrees |
| `last_improvement.pitch` | `last_improvement.rotation.pitch` | scalar | rad | conditions only | Last accepted score (base score first): pitch angle, -180 to 180 degrees: past vertical it goes on |
| `last_improvement.roll` | `last_improvement.rotation.roll` | scalar | rad | conditions only | Last accepted score (base score first): roll angle, -90 to 90 degrees; upside down, the pitch is past 90 or -90 |
| `last_improvement.freewheel` |  | boolean | 0 or 1 | conditions only | Last accepted score (base score first): Free-wheeling flag |
| `last_improvement.lateralcontact` |  | boolean | 0 or 1 | conditions only | Last accepted score (base score first): Lateral-contact flag |
| `last_improvement.sliding` | `last_improvement.is_sliding`, `last_improvement.is` | boolean | 0 or 1 | conditions only | Last accepted score (base score first): Car sliding flag |
| `last_improvement.gear` |  | integer | gear index | conditions only | Last accepted score (base score first): Current gear |
| `last_improvement.rpm` |  | scalar | native engine value | conditions only | Last accepted score (base score first): Engine RPM telemetry |
| `last_improvement.turning_rate` | `last_improvement.tr` | scalar | native engine value | conditions only | Last accepted score (base score first): Turning-rate telemetry |
| `last_improvement.turbo_type` | `last_improvement.tt` | integer | engine enum | conditions only | Last accepted score (base score first): Boost: 0 none, 1 a booster, 2 a roulette booster (its strength drawn at contact); 0 again when the boost ends |
| `last_improvement.turbo_boost_factor` | `last_improvement.tbf` | scalar | factor | conditions only | Last accepted score (base score first): The boost's multiplier: the booster's strength, or the roulette's draw; it keeps its last value once the boost ends, so read it while car.turbo_type is not 0 |
| `last_improvement.burnout` |  | boolean | 0 or 1 | conditions only | Last accepted score (base score first): Burnout flag: spinning, donut or fading out |
| `last_improvement.burnout_phase` |  | integer | 0..3 | conditions only | Last accepted score (base score first): Burnout phase: 0 none, 1 spinning, 2 donut, 3 fading out |
| `last_improvement.cps` |  | integer | checkpoints | conditions only | Last accepted score (base score first): Checkpoints taken, over all laps; every pass of the lap line and the finish counts as one (with 2 checkpoints a lap, 3 is the first lap or the finish) |
| `last_improvement.completed_laps` | `last_improvement.laps` | integer | laps | conditions only | Last accepted score (base score first): Completed laps, the finish included |
| `last_improvement.wheels.frontleft.groundcontact` |  | boolean | 0 or 1 | conditions only | Last accepted score (base score first): Wheel ground contact |
| `last_improvement.wheels.frontleft.is_sliding` | `last_improvement.wheels.frontleft.is` | boolean | 0 or 1 | conditions only | Last accepted score (base score first): Wheel sliding flag |
| `last_improvement.wheels.frontleft.surface` |  | integer | surface | conditions only | Last accepted score (base score first): The surface the wheel touches, one of the surface. names; 65535 without contact |
| `last_improvement.wheels.frontright.groundcontact` |  | boolean | 0 or 1 | conditions only | Last accepted score (base score first): Wheel ground contact |
| `last_improvement.wheels.frontright.is_sliding` | `last_improvement.wheels.frontright.is` | boolean | 0 or 1 | conditions only | Last accepted score (base score first): Wheel sliding flag |
| `last_improvement.wheels.frontright.surface` |  | integer | surface | conditions only | Last accepted score (base score first): The surface the wheel touches, one of the surface. names; 65535 without contact |
| `last_improvement.wheels.backleft.groundcontact` |  | boolean | 0 or 1 | conditions only | Last accepted score (base score first): Wheel ground contact |
| `last_improvement.wheels.backleft.is_sliding` | `last_improvement.wheels.backleft.is` | boolean | 0 or 1 | conditions only | Last accepted score (base score first): Wheel sliding flag |
| `last_improvement.wheels.backleft.surface` |  | integer | surface | conditions only | Last accepted score (base score first): The surface the wheel touches, one of the surface. names; 65535 without contact |
| `last_improvement.wheels.backright.groundcontact` |  | boolean | 0 or 1 | conditions only | Last accepted score (base score first): Wheel ground contact |
| `last_improvement.wheels.backright.is_sliding` | `last_improvement.wheels.backright.is` | boolean | 0 or 1 | conditions only | Last accepted score (base score first): Wheel sliding flag |
| `last_improvement.wheels.backright.surface` |  | integer | surface | conditions only | Last accepted score (base score first): The surface the wheel touches, one of the surface. names; 65535 without contact |
| `last_improvement.velocity.localpitch` |  | scalar | rad/s | conditions only | Last accepted score (base score first): signed spin about car-local X axis |
| `last_improvement.velocity.localyaw` |  | scalar | rad/s | conditions only | Last accepted score (base score first): signed spin about car-local Y axis |
| `last_improvement.velocity.localroll` |  | scalar | rad/s | conditions only | Last accepted score (base score first): signed spin about car-local Z axis |
| `surface.concrete` |  | integer | surface | conditions, custom targets and telemetry | Concrete, the number 0: car.wheels.frontleft.surface = surface.concrete |
| `surface.pavement` |  | integer | surface | conditions, custom targets and telemetry | Pavement, the number 1: car.wheels.frontleft.surface = surface.pavement |
| `surface.grass` |  | integer | surface | conditions, custom targets and telemetry | Grass, the number 2: car.wheels.frontleft.surface = surface.grass |
| `surface.ice` |  | integer | surface | conditions, custom targets and telemetry | Ice, the number 3: car.wheels.frontleft.surface = surface.ice |
| `surface.metal` |  | integer | surface | conditions, custom targets and telemetry | Metal, the number 4: car.wheels.frontleft.surface = surface.metal |
| `surface.sand` |  | integer | surface | conditions, custom targets and telemetry | Sand, the number 5: car.wheels.frontleft.surface = surface.sand |
| `surface.dirt` |  | integer | surface | conditions, custom targets and telemetry | Dirt, the number 6: car.wheels.frontleft.surface = surface.dirt |
| `surface.turbo` |  | integer | surface | conditions, custom targets and telemetry | Turbo, the number 7: car.wheels.frontleft.surface = surface.turbo |
| `surface.dirt_road` |  | integer | surface | conditions, custom targets and telemetry | Dirt road, the number 8: car.wheels.frontleft.surface = surface.dirt_road |
| `surface.rubber` |  | integer | surface | conditions, custom targets and telemetry | Rubber, the number 9: car.wheels.frontleft.surface = surface.rubber |
| `surface.sliding_rubber` |  | integer | surface | conditions, custom targets and telemetry | Sliding rubber, the number 10: car.wheels.frontleft.surface = surface.sliding_rubber |
| `surface.test` |  | integer | surface | conditions, custom targets and telemetry | Test, the number 11: car.wheels.frontleft.surface = surface.test |
| `surface.rock` |  | integer | surface | conditions, custom targets and telemetry | Rock, the number 12: car.wheels.frontleft.surface = surface.rock |
| `surface.water` |  | integer | surface | conditions, custom targets and telemetry | Water, the number 13: car.wheels.frontleft.surface = surface.water |
| `surface.wood` |  | integer | surface | conditions, custom targets and telemetry | Wood, the number 14: car.wheels.frontleft.surface = surface.wood |
| `surface.danger` |  | integer | surface | conditions, custom targets and telemetry | Danger, the number 15: car.wheels.frontleft.surface = surface.danger |
| `surface.asphalt` |  | integer | surface | conditions, custom targets and telemetry | Asphalt, the number 16: car.wheels.frontleft.surface = surface.asphalt |
| `surface.wet_dirt_road` |  | integer | surface | conditions, custom targets and telemetry | Wet dirt road, the number 17: car.wheels.frontleft.surface = surface.wet_dirt_road |
| `surface.wet_asphalt` |  | integer | surface | conditions, custom targets and telemetry | Wet asphalt, the number 18: car.wheels.frontleft.surface = surface.wet_asphalt |
| `surface.wet_pavement` |  | integer | surface | conditions, custom targets and telemetry | Wet pavement, the number 19: car.wheels.frontleft.surface = surface.wet_pavement |
| `surface.wet_grass` |  | integer | surface | conditions, custom targets and telemetry | Wet grass, the number 20: car.wheels.frontleft.surface = surface.wet_grass |
| `surface.snow` |  | integer | surface | conditions, custom targets and telemetry | Snow, the number 21: car.wheels.frontleft.surface = surface.snow |
| `surface.resonant_metal` |  | integer | surface | conditions, custom targets and telemetry | Resonant metal, the number 22: car.wheels.frontleft.surface = surface.resonant_metal |
| `surface.golf_ball` |  | integer | surface | conditions, custom targets and telemetry | Golf ball, the number 23: car.wheels.frontleft.surface = surface.golf_ball |
| `surface.golf_wall` |  | integer | surface | conditions, custom targets and telemetry | Golf wall, the number 24: car.wheels.frontleft.surface = surface.golf_wall |
| `surface.golf_ground` |  | integer | surface | conditions, custom targets and telemetry | Golf ground, the number 25: car.wheels.frontleft.surface = surface.golf_ground |
| `surface.turbo2` |  | integer | surface | conditions, custom targets and telemetry | Turbo 2, the number 26: car.wheels.frontleft.surface = surface.turbo2 |
| `surface.bumper` |  | integer | surface | conditions, custom targets and telemetry | Bumper, the number 27: car.wheels.frontleft.surface = surface.bumper |
| `surface.not_collidable` |  | integer | surface | conditions, custom targets and telemetry | Not collidable, the number 28: car.wheels.frontleft.surface = surface.not_collidable |
| `surface.free_wheeling` |  | integer | surface | conditions, custom targets and telemetry | Free wheeling, the number 29: car.wheels.frontleft.surface = surface.free_wheeling |
| `surface.turbo_roulette` |  | integer | surface | conditions, custom targets and telemetry | Turbo roulette, the number 30: car.wheels.frontleft.surface = surface.turbo_roulette |
| `camera.position` |  | vector | m | telemetry only | The race view's camera position |
| `camera.x` |  | scalar | m | telemetry only | The race view's camera position component |
| `camera.y` |  | scalar | m | telemetry only | The race view's camera position component |
| `camera.z` |  | scalar | m | telemetry only | The race view's camera position component |
| `race.stunts` | `car.points` | integer | points | conditions, custom targets and telemetry | The current total after this tick (Stunts maps) |
| `target.score` |  | scalar | the target's unit | telemetry only | The target's score of the shown run, as the target ranks it |
| `target.deadline` |  | scalar | s | telemetry only | The Stunts target's deadline |
| `run.name` |  | text |  | telemetry only | The shown run's name |
| `target.name` |  | text |  | telemetry only | The target's name |
| `target.summary` |  | text |  | telemetry only | The target's result for the shown run |
| `target.now` |  | text |  | telemetry only | How the target scores the shown run at this time |
| `target.readout` |  | text |  | telemetry only | Target name, result and the score now, one per line |
| `conditions.acceptance` |  | text |  | telemetry only | Whether the Conditions hold at this time, in colour |

## Functions

| Function | Aliases | Result | Units | Context | Meaning | Example |
| --- | --- | --- | --- | --- | --- | --- |
| `kmh` |  | scalar | km/h | conditions, custom targets and telemetry | Convert m/s to km/h | `kmh(car.speed)` |
| `deg` |  | scalar | degrees | conditions, custom targets and telemetry | Convert radians to degrees | `deg(car.yaw)` |
| `distance` |  | scalar | input vector units | conditions, custom targets and telemetry | Euclidean distance between two vectors, from a point to one of the map's triggers in metres (see Triggers), or from a wheel's collision shape to a point (below 0 inside it) | `distance(car.position, (0,0,0))` |
| `inside` |  | boolean | holds or not | conditions and telemetry | The car's position is in that box or shape of the map (see Triggers) | `inside(box1)` |
| `abs` |  | scalar | its argument's | conditions, custom targets and telemetry | Absolute value | `abs(car.vel.x)` |
| `sqrt` |  | scalar |  | conditions, custom targets and telemetry | Square root (a negative gives no value) | `sqrt(car.vel.x * car.vel.x + car.vel.z * car.vel.z)` |
| `round` |  | scalar | its argument's | conditions, custom targets and telemetry | Nearest whole number, halves away from zero | `round(kmh(car.speed))` |
| `min` |  | scalar | its arguments' | conditions, custom targets and telemetry | The smaller of two values | `min(car.y, 100)` |
| `max` |  | scalar | its arguments' | conditions, custom targets and telemetry | The larger of two values | `max(car.y, 100)` |
| `ticks_at_least` |  | scalar | 0 or 1 | conditions and custom targets | Whether a condition held on at least that many of the last ticks, this one included (see The latest ticks); alone on a line it is a condition | `ticks_at_least(7, 8, car.y > 10)` |
| `ticks_ago` |  | scalar | its value's | conditions and custom targets | A value that many ticks ago, 0 to 31 (see The latest ticks) | `ticks_ago(10, car.speed)` |
| `sum_ticks` |  | scalar | its value's | conditions and custom targets | The sum of a value over the last ticks, this one included, 1 to 32 (see The latest ticks) | `sum_ticks(8, car.velocity.localpitch)` |
| `max_ticks` |  | scalar | its value's | conditions and custom targets | The largest of a value over the last ticks, this one included, 1 to 32 (see The latest ticks) | `max_ticks(20, car.y)` |
| `first` |  | scalar | 0 or 1 | custom targets only | 1 on the first tick of the target's time window where a condition holds, 0 on every other tick (see First entry into a box or shape) | `first(kmh(car.speed) > 300)` |
| `entry_time` |  | scalar | s | custom targets only | The race time at which the car's position enters a box or shape of the map, worked out within the tick; 0 on a tick where it doesn't (see First entry into a box or shape) | `entry_time(box1)` |
| `entry_speed` |  | scalar | m/s | custom targets only | The car's speed as its position enters a box or shape of the map, worked out within the tick; 0 on a tick where it doesn't (see First entry into a box or shape) | `entry_speed(box1)` |
| `time_since` |  | scalar | wall-clock s | conditions only | Elapsed search time since a search timestamp; not simulation time | `time_since(last_improvement.time)` |
| `variable` | `var` | vector | m | point-target conditions | Active point-target position; unavailable for other targets | `variable("bf_target_point")` |

`variable`/`var` resolve constants supplied by the caller. The application currently supplies only the vector `bf_target_point`, and only to conditions when the Point target is selected. Other names are rejected, not silently zero.
