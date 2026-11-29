# Targets

The target says what makes a run better: it gives each attempt a score. The search replaces its best only when an attempt scores better, so the target is how you aim it.

## Time window {#window}

**Speed**, **Point**, **Car pose**, **Closer to a checkpoint**, **Scripted** and **Time** look at the run only inside their own time window, and take the best moment in it: the highest speed, the closest approach. Which moment that is depends on where the window is. Nothing can change before the earliest pass window, so (except for Scripted and Time) a target window that starts earlier starts there instead.

[[diagram:evaluation-window]]

- A window that contains the moment you care about lets the search improve that moment, however it gets there.
- A window that ends **before** the moment you care about only sees up to its last tick. For a Point the car would reach closest a bit later, the search then pulls that closest approach earlier, to be as close as possible by the window's end: a way to ask for "get there sooner".

The other targets have no window. **Finish time**, **Boxes and shapes** and **Gates** watch the run from the start of the earliest pass window to the search end; **Checkpoints** watches the whole run; **Stunt points** reads one moment.

The target's window is not the passes' window: the passes say what may change, the target says when the result is judged.

## Speed {#velocity}

The highest speed inside the window, in km/h: the total speed, or the speed along a direction. The direction is fixed (typed, or copied from the car's travel or heading at the time shown) or towards a point. Along a direction, only the part of the speed along it counts; sideways speed counts for nothing.

Measured at one moment (a window of a single tick), more speed there often goes with being further along, but not always: a run can be faster at that tick and behind overall (a wider line, a later brake). Check the time to the next checkpoint before keeping.

## Point {#point}

How close the car gets to a point you place, inside the window. Every centimetre closer counts, so it works even when the base run is far from the point: the search walks the run towards it. Place the point where the line should go (over an edge, into a gap), then, once the run gets there, switch to a target that rewards time or speed.

## Car pose {#pose}

How close the car gets to a whole pose: a position and an orientation. The score is the distance in metres and the angle in radians, mixed by **Rotation weight**: at 50 %, 1 m off counts the same as 1 radian (57°) off. **Axis weights** (the chart) say how much each axis counts within the position and within the orientation.

To care only about orientation, set the position axes to zero (and roll too, if only the direction of the nose matters).

## Boxes and shapes {#volumes}

When the car first enters a box (or a shape you draw), or how fast it enters. The entry time is worked out within the tick, like the finish, so two runs entering on the same tick are still told apart.

A box gives the search nothing to climb until an attempt enters it: if the base doesn't enter it yet, aim with a Point first.

A box's faces are aligned with the map. When the run crosses a face at an angle, two runs equally far along can enter it at different times, depending on where they hit it: improvements along the line can go unnoticed.

[[diagram:box-diagonal]]

A shape drawn on a plane at the right angle, or a point target, avoids this.

## Gates {#gates}

A list of gates crossed in order, each with optional limits (position across, height, speed, heading, wheels on the ground). The time the car crosses the last gate is what the search lowers; the others are waypoints that must be crossed within their limits. Gates run on the CPU backends with exact physics only.

## Stunt points {#stunts}

The stunt score the game shows at a time you set, for Stunts maps: the search raises it. A figure counts once the game adds its points.

## Time {#time}

The first moment in the window when all your Conditions are true; the search moves it earlier, or later if you choose (for example the first moment the car touches the ground again after a jump, to stay in the air longer). The Conditions are the target: `car.cps >= 2` and `kmh(car.speed) > 250` give the earliest moment the car has two checkpoints at over 250 km/h.

## Finish time {#finish}

The finish time finer than a tick: ForeverTAS works out when, within the finishing tick, the car's body reaches the line (to the nanosecond), so two runs finishing on the same tick are still told apart. The game's own timer only shows the tick.

[[diagram:precise-finish]]

Because the body is what counts, the car's angle at the line matters: a tilted car can touch it sooner. The search quickly learns to tilt the car at the line for a tiny gain. After that, a better line only counts if it beats that tilted finish too, which is harder. So find the line first with a box or a point just before the finish, then search on the finish time.

## Checkpoints {#checkpoints}

When the car reaches a checkpoint (or the finish) you pick; the search makes it earlier. Which one is set by its **checkpoint number** in the lap (1 is the first one the car takes) and its **lap**. To ask for one particular checkpoint on the map when the order can change, also set its **map slot** (each checkpoint's fixed number, from 0; the race view shows them); the **event index** (counted over the whole race) picks one pass of a checkpoint taken more than once. A run that matches none of them never scores. **Evaluate base** shows the numbers your base run reaches.

Like a box, it gives the search nothing to climb until an attempt gets there: if the base doesn't reach the checkpoint yet, use **Closer to a checkpoint** first.

## Closer to a checkpoint {#distance}

How close the car gets to a checkpoint's trigger. Runs that reach the trigger beat every run that doesn't, and among them the earliest wins; runs that don't reach it are ranked by how close they got. Measured in a straight line, or around the walls near the trigger, so a trigger behind a wall isn't "close" through it.

## Scripted {#scripted}

A target you write, from the same properties the Conditions use: one `min`, `max` or `target VALUE` line per goal. Each line is worked out on every tick of the window where the Conditions hold, and keeps its best value: the lowest for `min`, the highest for `max`, the closest to VALUE for `target`. Results show one column per line; the first line is the one Results and History sort by.

With several lines, a run replaces the best only if it is at least as good on every line and better on one. A run better on one line but worse on another doesn't: neither is better than the other. Every extra line makes improvements rarer, so keep to the goals you need.

[[diagram:pareto]]

## Conditions {#conditions}

Rules every result must follow, one per line: `kmh(car.speed) > 300`, `car.cps >= 3`, `input.brake = 0`. They work tick by tick: a tick where a rule fails doesn't count for the target, however good it is. A run with no tick where they all hold has no score.

Conditions keep the search away from runs you don't want (losing too much speed, taking the wrong route). But a condition the base doesn't meet yet is all-or-nothing: until one attempt meets it, the search has nothing to climb. Use them to fence the search in, rarely to ask for something new.

Combine rules on one line with `and` (`&&`) and `or` (`||`); `and` goes before `or`, and brackets group. `#` and `//` start a comment. The Properties and functions list shows every name; the telemetry (race view) uses the same language, so you can watch a value before you write a rule on it.
