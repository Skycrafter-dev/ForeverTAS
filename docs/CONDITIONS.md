# Condition and Custom-Target Reference

Generated from the parser's symbol catalog. Regenerate with `forevertas-condition-catalog-tests --write-doc docs/CONDITIONS.md`.

## Setup and Preflight

ForeverTAS runs standalone against a readable installed TMUF Packs directory and a replay or Challenge.Gbx. No in-game plugin is required for local search. The scenario supplies the map, not the control script. An empty base script is valid and means no scripted controls; File > Extract inputs from replay imports replay controls. Exported scripts are text; applying them in a game is a separate workflow and may require an external tool.

Start remains disabled while the validation message identifies invalid paths, script syntax, horizon, target/pass windows, conditions, or an unavailable backend. Correct that message and recheck. Device/runtime errors discovered during loading are reported separately. Choose CPU Reference or CPU Optimized when a GPU route is unavailable; this is not an automatic fallback.

## Syntax

Conditions use one boolean expression per line; all non-comment lines must hold. Comparisons are `> < >= <= = == !=` (`=` and `==` are equivalent). Combine comparisons with `AND`/`&&` and `OR`/`||`; AND binds more tightly than OR, and parentheses override precedence. Arithmetic is `+ - * /` with parentheses and binds more tightly than comparisons. Names are case-insensitive. Vectors are accepted by `distance`; vector literals contain three numbers, e.g. `(0, 0, 0)`. Boolean fields are numeric 0 or 1. Invalid expressions produce a line/column diagnostic.

`#` and `//` start comments outside double-quoted external variable names, including inline comments. Quoted names may escape quotes and backslashes with a backslash. Comment-only conditions impose no constraint. Each condition script or individual custom-target expression is limited to 16,384 source bytes, 64 nesting levels, 2048 instructions, and 32 stacked values. Arithmetic and comparisons require scalars; use `distance` for vectors.

`let NAME = VALUE` names a value (a number, a vector or any expression, which may use names defined above it) in conditions and custom targets: the lines below read `NAME` as `(VALUE)`, and a later `let` of the same name replaces it from there on. Example: `let limit = 300` then `kmh(car.speed) > limit`. Saved targets and conditions show some of their lets as inputs. A let can't take a name the scripts already use (`car`, `race`, `min`...).

Custom targets use `min EXPRESSION`, `max EXPRESSION`, or `target VALUE EXPRESSION`, one per line. Search-clock values are not car-state objectives and are rejected there. `car.prev.` reads any car or wheel value as the previous tick left it (`car.prev.wheels.frontleft.groundcontact`, `car.prev.gear`), not another candidate's; a search on a graphics card reads at most 8 different ones besides the position, speeds and angles. Conditions filter eligible observations; they do not stop the simulation.

To reach a state as early (or as late) as possible, use the Time target: it scores the first tick in its evaluation window on which every condition holds, at 10 ms tick precision. A run whose conditions never hold has no score, not a zero-time success.

For multilap constraints use `car.completed_laps >= 1` (alias `car.laps`) to require the first finish passage, or the Time target with that condition to reach it as early as possible. `car.cps` counts accepted ordinary checkpoints cumulatively across laps and deliberately excludes finish passages.

The Properties and functions panel is always shown below both editors. It browses names as a tree: `car` opens to `car.prev`, `car.wheels` and the other car properties, so each level stays short. While you type in the editor, its search follows the word at the caret: the text before the last dot opens that branch and the rest filters it. Ctrl+Space moves focus to the results for keyboard selection. Selecting an entry replaces the word at the caret with the canonical spelling. Aliases remain valid.

## Triggers

The map's boxes, shapes and car poses (the Triggers panel) are named in conditions, custom targets and the telemetry. A name matches whatever its case and spaces: `box1` is "Box 1", `lshape` is "L shape"; quote it for the exact name, `inside("Uber box")`. A name the map doesn't have is an error (`no trigger called 'box9' on this map`). A search uses the triggers as they are when it starts: moving one later changes nothing for it.

- `inside(NAME)` holds while the car's position (`car.position`) is in that box or shape at the tick being judged. A box is aligned with the map's axes, its faces included. A shape is its polygon on its plane, from its origin up to its depth along the plane's normal, edges and faces included. A car pose has no inside: `inside(pose1)` is an error. It is a condition by itself, combined with `and`, `or` and brackets like a comparison, not a number (`inside(box1) = 1` is an error): `inside(box1) and kmh(car.speed) > 300`. In the telemetry, `{inside(box1)}` shows 1 or 0. Custom targets can't use it; use the distance there.
- `distance(POINT, NAME)` is the distance in metres from POINT to the trigger: to the nearest point of a box or shape (0 inside it), to a car pose's position. POINT is `car.position`, `car.prev.position` or a point `(x, y, z)` (any vector for a car pose). Conditions (`distance(car.position, shape1) < 2`), custom targets (`min distance(car.position, box1)`) and the telemetry can use it.

Both are made of the operations every engine already runs (CPU, CUDA, HIP, Approximate), so they work on all of them. They take instructions from the 2048 of a line or expression: about 25 for `inside` of a box and 60 for its distance; for a shape, about 10 per corner for `inside` (more when the polygon is concave) and about 100 per corner for its distance. A custom target searched on a graphics card (or on several devices) has 256 operations for all its lines together: a shape's distance there needs a search on this computer's CPU alone.

## Telemetry

The race view's Scripted telemetry is text with values in braces, each an expression of this language (or a comparison: 1 when it holds, else 0) on the shown run at the shown time, with an optional `:N` for N decimals (2 by default): `Speed {kmh(car.speed):1} km/h`. Names marked telemetry only come from the race view (the camera, the target's readout); a text name is written alone in its braces. Search values (conditions only) are not the run's and are refused there. `{{` and `}}` write braces.

## Symbols

| Name | Aliases | Type | Units | Context | Meaning |
| --- | --- | --- | --- | --- | --- |
| `car.position` | `car.pos` | vector | m | conditions, custom targets and telemetry | Current tick: world position |
| `car.velocity` | `car.vel` | vector | m/s | conditions, custom targets and telemetry | Current tick: world velocity |
| `car.localvelocity` | `car.localvel` | vector | m/s | conditions, custom targets and telemetry | Current tick: car-local velocity |
| `car.position.x` | `car.x` | scalar | m | conditions, custom targets and telemetry | Current tick: world position component |
| `car.velocity.x` | `car.vel.x` | scalar | m/s | conditions, custom targets and telemetry | Current tick: world velocity component |
| `car.localvelocity.x` | `car.localvel.x` | scalar | m/s | conditions, custom targets and telemetry | Current tick: car-local velocity component |
| `car.velocity.pitch` | `car.vel.pitch` | scalar | rad/s | conditions, custom targets and telemetry | Current tick: angular velocity component |
| `car.position.y` | `car.y` | scalar | m | conditions, custom targets and telemetry | Current tick: world position component |
| `car.velocity.y` | `car.vel.y` | scalar | m/s | conditions, custom targets and telemetry | Current tick: world velocity component |
| `car.localvelocity.y` | `car.localvel.y` | scalar | m/s | conditions, custom targets and telemetry | Current tick: car-local velocity component |
| `car.velocity.yaw` | `car.vel.yaw` | scalar | rad/s | conditions, custom targets and telemetry | Current tick: angular velocity component |
| `car.position.z` | `car.z` | scalar | m | conditions, custom targets and telemetry | Current tick: world position component |
| `car.velocity.z` | `car.vel.z` | scalar | m/s | conditions, custom targets and telemetry | Current tick: world velocity component |
| `car.localvelocity.z` | `car.localvel.z` | scalar | m/s | conditions, custom targets and telemetry | Current tick: car-local velocity component |
| `car.velocity.roll` | `car.vel.roll` | scalar | rad/s | conditions, custom targets and telemetry | Current tick: angular velocity component |
| `car.speed` |  | scalar | m/s | conditions, custom targets and telemetry | Current tick: world velocity magnitude |
| `car.localspeed` |  | scalar | m/s | conditions, custom targets and telemetry | Current tick: car-local velocity magnitude |
| `car.yaw` | `car.rotation.yaw` | scalar | rad | conditions, custom targets and telemetry | Current tick: yaw angle |
| `car.pitch` | `car.rotation.pitch` | scalar | rad | conditions, custom targets and telemetry | Current tick: pitch angle |
| `car.roll` | `car.rotation.roll` | scalar | rad | conditions, custom targets and telemetry | Current tick: roll angle |
| `car.prev.position` | `car.prev.pos` | vector | m | conditions, custom targets and telemetry | Previous tick: world position |
| `car.prev.velocity` | `car.prev.vel` | vector | m/s | conditions, custom targets and telemetry | Previous tick: world velocity |
| `car.prev.localvelocity` | `car.prev.localvel` | vector | m/s | conditions, custom targets and telemetry | Previous tick: car-local velocity |
| `car.prev.position.x` | `car.prev.x` | scalar | m | conditions, custom targets and telemetry | Previous tick: world position component |
| `car.prev.velocity.x` | `car.prev.vel.x` | scalar | m/s | conditions, custom targets and telemetry | Previous tick: world velocity component |
| `car.prev.localvelocity.x` | `car.prev.localvel.x` | scalar | m/s | conditions, custom targets and telemetry | Previous tick: car-local velocity component |
| `car.prev.velocity.pitch` | `car.prev.vel.pitch` | scalar | rad/s | conditions, custom targets and telemetry | Previous tick: angular velocity component |
| `car.prev.position.y` | `car.prev.y` | scalar | m | conditions, custom targets and telemetry | Previous tick: world position component |
| `car.prev.velocity.y` | `car.prev.vel.y` | scalar | m/s | conditions, custom targets and telemetry | Previous tick: world velocity component |
| `car.prev.localvelocity.y` | `car.prev.localvel.y` | scalar | m/s | conditions, custom targets and telemetry | Previous tick: car-local velocity component |
| `car.prev.velocity.yaw` | `car.prev.vel.yaw` | scalar | rad/s | conditions, custom targets and telemetry | Previous tick: angular velocity component |
| `car.prev.position.z` | `car.prev.z` | scalar | m | conditions, custom targets and telemetry | Previous tick: world position component |
| `car.prev.velocity.z` | `car.prev.vel.z` | scalar | m/s | conditions, custom targets and telemetry | Previous tick: world velocity component |
| `car.prev.localvelocity.z` | `car.prev.localvel.z` | scalar | m/s | conditions, custom targets and telemetry | Previous tick: car-local velocity component |
| `car.prev.velocity.roll` | `car.prev.vel.roll` | scalar | rad/s | conditions, custom targets and telemetry | Previous tick: angular velocity component |
| `car.prev.speed` |  | scalar | m/s | conditions, custom targets and telemetry | Previous tick: world velocity magnitude |
| `car.prev.localspeed` |  | scalar | m/s | conditions, custom targets and telemetry | Previous tick: car-local velocity magnitude |
| `car.prev.yaw` | `car.prev.rotation.yaw` | scalar | rad | conditions, custom targets and telemetry | Previous tick: yaw angle |
| `car.prev.pitch` | `car.prev.rotation.pitch` | scalar | rad | conditions, custom targets and telemetry | Previous tick: pitch angle |
| `car.prev.roll` | `car.prev.rotation.roll` | scalar | rad | conditions, custom targets and telemetry | Previous tick: roll angle |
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
| `car.cps` |  | integer | checkpoints | conditions, custom targets and telemetry | Cumulative accepted ordinary checkpoints across laps; excludes finish passages |
| `car.completed_laps` | `car.laps` | integer | laps | conditions, custom targets and telemetry | Completed laps, including the final finish passage; separate from car.cps |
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
| `car.wheels.frontleft.surface` |  | integer | engine enum | conditions, custom targets and telemetry | Wheel contact surface ID |
| `car.wheels.frontleft.geometry` |  | geometry | m | conditions, custom targets and telemetry | Wheel collision shape: distance(car.wheels.frontleft.geometry, (x, y, z)) measures to its surface (below 0 inside) |
| `car.wheels.frontright.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel ground contact |
| `car.wheels.frontright.is_sliding` | `car.wheels.frontright.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel sliding flag |
| `car.wheels.frontright.surface` |  | integer | engine enum | conditions, custom targets and telemetry | Wheel contact surface ID |
| `car.wheels.frontright.geometry` |  | geometry | m | conditions, custom targets and telemetry | Wheel collision shape: distance(car.wheels.frontright.geometry, (x, y, z)) measures to its surface (below 0 inside) |
| `car.wheels.backleft.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel ground contact |
| `car.wheels.backleft.is_sliding` | `car.wheels.backleft.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel sliding flag |
| `car.wheels.backleft.surface` |  | integer | engine enum | conditions, custom targets and telemetry | Wheel contact surface ID |
| `car.wheels.backleft.geometry` |  | geometry | m | conditions, custom targets and telemetry | Wheel collision shape: distance(car.wheels.backleft.geometry, (x, y, z)) measures to its surface (below 0 inside) |
| `car.wheels.backright.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel ground contact |
| `car.wheels.backright.is_sliding` | `car.wheels.backright.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Wheel sliding flag |
| `car.wheels.backright.surface` |  | integer | engine enum | conditions, custom targets and telemetry | Wheel contact surface ID |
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
| `car.prev.cps` |  | integer | checkpoints | conditions, custom targets and telemetry | Previous tick: Cumulative accepted ordinary checkpoints across laps; excludes finish passages |
| `car.prev.completed_laps` | `car.prev.laps` | integer | laps | conditions, custom targets and telemetry | Previous tick: Completed laps, including the final finish passage; separate from car.cps |
| `car.prev.wheels.frontleft.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel ground contact |
| `car.prev.wheels.frontleft.is_sliding` | `car.prev.wheels.frontleft.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel sliding flag |
| `car.prev.wheels.frontleft.surface` |  | integer | engine enum | conditions, custom targets and telemetry | Previous tick: Wheel contact surface ID |
| `car.prev.wheels.frontright.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel ground contact |
| `car.prev.wheels.frontright.is_sliding` | `car.prev.wheels.frontright.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel sliding flag |
| `car.prev.wheels.frontright.surface` |  | integer | engine enum | conditions, custom targets and telemetry | Previous tick: Wheel contact surface ID |
| `car.prev.wheels.backleft.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel ground contact |
| `car.prev.wheels.backleft.is_sliding` | `car.prev.wheels.backleft.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel sliding flag |
| `car.prev.wheels.backleft.surface` |  | integer | engine enum | conditions, custom targets and telemetry | Previous tick: Wheel contact surface ID |
| `car.prev.wheels.backright.groundcontact` |  | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel ground contact |
| `car.prev.wheels.backright.is_sliding` | `car.prev.wheels.backright.is` | boolean | 0 or 1 | conditions, custom targets and telemetry | Previous tick: Wheel sliding flag |
| `car.prev.wheels.backright.surface` |  | integer | engine enum | conditions, custom targets and telemetry | Previous tick: Wheel contact surface ID |
| `camera.position` |  | vector | m | telemetry only | The race view's camera position |
| `camera.x` |  | scalar | m | telemetry only | The race view's camera position component |
| `camera.y` |  | scalar | m | telemetry only | The race view's camera position component |
| `camera.z` |  | scalar | m | telemetry only | The race view's camera position component |
| `race.stunts` |  | integer | points | telemetry only | Stunt points so far (maps that count stunts) |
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
| `time_since` |  | scalar | wall-clock s | conditions only | Elapsed search time since a search timestamp; not simulation time | `time_since(last_improvement.time)` |
| `variable` | `var` | vector | m | point-target conditions | Active point-target position; unavailable for other targets | `variable("bf_target_point")` |

`variable`/`var` resolve constants supplied by the caller. The application currently supplies only the vector `bf_target_point`, and only to conditions when the Point target is selected. Other names are rejected, not silently zero.
