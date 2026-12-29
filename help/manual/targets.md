# Targets

The target says what makes a run better: it gives each attempt a score. The search replaces its best only when an attempt scores better, so the target is how you aim it.

## Time window {#window}

**Speed**, **Point**, **Car pose**, **Distance**, **Custom** and **Time** look at the run only inside their own time window, and take the best moment in it: the highest speed, the closest approach. Which moment that is depends on where the window is. Nothing can change before the earliest pass window, so (except for Custom and Time) a target window that starts earlier starts there instead.

[[diagram:evaluation-window]]

- A window that contains the moment you care about lets the search improve that moment, however it gets there.
- A window that ends **before** the moment you care about only sees up to its last tick. For a Point the car would reach closest a bit later, the search then pulls that closest approach earlier, to be as close as possible by the window's end: a way to ask for "get there sooner".

The other targets have no window. **Finish time**, **Box or shape** and **Gates** watch the run from the start of the earliest pass window to the search end; **Checkpoint time** watches the whole run; **Stunt points** reads one moment.

The target's window is not the passes' window: the passes say what may change, the target says when the result is judged.

### Setting a window

A window shows as two bars over the run's inputs, with the checkpoints as lines and the time shown in gold:

- The thin bar is the whole run. Click beside the window to move it there, or drag it. Its length always stays, so even on a long run this bar never resizes the window by accident.
- The bar under it shows the window up close, with a little of the run on each side and the times underneath. Drag an end to set it, or the window to move it. After grabbing an end, ← and → move it a tick, Shift+← and Shift+→ ten ticks.

Its start and end can also be typed, in the time units you chose; the small clock in each sets it to the time shown. The **⋯** button sets it in one click: **Full run**, **Now to end**, or **Until the search's end** (the window then ends wherever the search ends).

## Speed {#velocity}

The highest speed inside the window, in km/h: the total speed, or the speed along a direction. The direction is fixed (typed, or copied from the car's travel or heading at the time shown) or towards a point. Along a direction, only the part of the speed along it counts; sideways speed counts for nothing.

Measured at one moment (a window of a single tick), more speed there often goes with being further along, but not always: a run can be faster at that tick and behind overall (a wider line, a later brake). Check the time to the next checkpoint before keeping.

## Point {#point}

How close the car gets to a point you place, inside the window. Every centimetre closer counts, so it works even when the base run is far from the point: the search walks the run towards it. Place the point where the line should go (over an edge, into a gap), then, once the run gets there, switch to a target that rewards time or speed.

## Triggers {#triggers}

Triggers are boxes, shapes and car poses you place on the map. The **Box or shape** target times the car going into a box or shape, the **Car pose** target measures how close the car gets to a pose, and conditions can check whether the car is inside a trigger or how far it is from one.

They live in the **Triggers** panel (View > Triggers, next to Target), which lists every trigger on the map. Each row shows a trigger's name, where it is, and the name conditions use for it.

- **Add box**, **Add shape** and **Add car pose** put a new one where the car is at the time shown on the timeline (a new pose isn't turned yet: use **Rotation from** Car).
- Click a row to edit that trigger under the list. While the panel is shown, you can also move it in the race view: drag a box's arrows to move it, the squares between them to slide it in a plane, the cubes to resize it (the white one: all sides at once) and the circles to turn it (hold Ctrl for 15° steps; the white one turns it about your line of sight; the angle turned so far, from 0, is written beside them). A car pose has the same handles, without the cubes.
- The Target panel can edit the trigger its target uses: **Edit** beside the box, shape or pose list shows the same editor there (and the handles in the race view), for the one chosen.
- A **box** has a centre and a size in metres, and a **Rotation** in degrees about x (pitch), y (yaw) and z (roll). A box turned about one axis only runs everywhere; one turned about several runs on this computer's CPU with exact physics.
- A **shape** is an outline drawn on a plane and given a depth. Pick the plane (the ground for most, an upright plane for walls and gates), click **Draw polygon**, click its corners in the race view, then **Finish polygon**. The corners are listed underneath, where you can change or remove any of them.
- A **car pose** is a position and a rotation (yaw, pitch and roll). **Position from** and **Rotation from** copy them from the car at the time shown, or from the camera. **Down to the ground** lowers the pose until the car rests on what's under it (a wheel touching it), keeping x, z and the rotation: then adjusting x and z by hand keeps it on the ground. **Lock wheel** is an aid for editing (the target never uses it): click a wheel of the little car to keep its lowest point where it is (or on a point you type, such as a corner where many triangles meet): turning the pose then turns the car about that point, so the wheel stays on it. Click it again to unlock. With **The car buttons also set the time window** on, the Car buttons also move the Car pose target's window to that moment.
- **Move to** puts a box or shape at the car or the camera. **Duplicate**, **Focus** and **Remove** work on the trigger you're editing; Undo brings a removed one back.
- **Use** picks the trigger for its target and moves the camera to it: a box or shape for Box or shape, a pose for Car pose. The target's settings have the same choice as a list. A frame marks the box, the shape and the pose picked so far, one of each.

Triggers belong to the map, not to a tab: every tab and TAS on the same map has the same ones, and each tab only picks which one its target uses. A settings code that comes with its own triggers adds them to the map without changing yours; if the name is taken, the new one gets a number, like "Box 1 2".

In conditions, custom targets and the telemetry, a trigger is named in lower case without spaces: "Box 1" is `box1`. Put the name in quotes to match it exactly: `inside("Uber box")`.

- `inside(box1)` is true while the car is in that box or shape, on the tick being checked, whatever the target: `inside(box1) and kmh(car.speed) > 300`.
- `distance(car.position, shape1)` is how far the car is from it in metres: from the nearest point of a box or shape (0 inside it), or from a pose's position. `distance(car.position, shape1) < 2` keeps the car within 2 m of the shape, and a custom target can use it too, for example `min distance(car.position, box1)`.
- `distance(car.wheels.frontleft.geometry, (x, y, z))` is how far a wheel's collision shape is from a point, in metres: from its surface, where the car's body and that wheel's suspension have it (below 0 when the point is inside it). Any wheel: `frontleft`, `frontright`, `backleft`, `backright`. To bring a wheel onto a vertex, for example, a custom target `min distance(car.wheels.backleft.geometry, (512.5, 24, 380.25))`.

A search uses the triggers as they were when it started: moving one while it runs doesn't change that search.

## Car pose {#pose}

How close the car gets to a whole pose (one of the map's triggers): a position and an orientation. The score is the distance in metres and the angle in radians, mixed by **Rotation weight**: at 50 %, 1 m off counts the same as 1 radian (57°) off. **Axis weights** (the chart, under **More**) say how much each axis counts within the position and within the orientation.

To care only about orientation, set the position axes to zero (and roll too, if only the direction of the nose matters).

## Box or shape {#volumes}

When the car first enters a box (or a shape you draw), or how fast it enters. The box or shape is one of the map's triggers (see Triggers above). The entry time is worked out within the tick, like the finish, so two runs entering on the same tick are still told apart.

A box gives the search nothing to climb until an attempt enters it: if the base doesn't enter it yet, aim with a Point first.

A new box's faces are aligned with the map. When the run crosses a face at an angle, two runs equally far along can enter it at different times, depending on where they hit it: improvements along the line can go unnoticed.

[[diagram:box-diagonal]]

Turning the box until the run crosses its face straight on (its yaw is enough on flat ground), a shape drawn on a plane at the right angle, or a point target avoids this.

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

## Checkpoint time {#checkpoints}

When the car reaches a checkpoint you pick; the search makes it earlier (for the finish, use **Finish time**). The shown run's checkpoints are listed with the time it reaches each: a click picks one. One it doesn't reach yet is set by its **checkpoint number** in the lap (1 is the first one the car takes) and its **lap** (on maps with laps). Under **More**, to ask for one particular checkpoint on the map when the order can change, set its **map slot** (each checkpoint's fixed number, from 0; the race view shows them); **Passage** (counted over the whole race) picks one pass of a checkpoint taken more than once. A run that matches none of them never scores. **Evaluate base** shows the numbers your base run reaches.

Like a box, it gives the search nothing to climb until an attempt gets there: if the base doesn't reach the checkpoint yet, use **Distance** first.

## Distance {#distance}

How close the car gets to a checkpoint's trigger, or the finish's. Runs that reach the trigger beat every run that doesn't, and among them the earliest wins; runs that don't reach it are ranked by how close they got. Measured in a straight line, or around the walls near the trigger, so a trigger behind a wall isn't "close" through it. It's measured where the game itself looks for the car's touches: within each tick, before the car bounces off anything, with the wheels where their suspension and steering hold them, and only against the trigger's sides the car can touch from where it is. A car overlapping the trigger without the game counting it reads below 0 m (how deep it is), so a search keeps pushing in until the game counts it.

## Custom {#scripted}

A target you write, from the same properties the Conditions use: one `min`, `max` or `target VALUE` line per goal. Each line is worked out on every tick of the window where the Conditions hold, and keeps its best value: the lowest for `min`, the highest for `max`, the closest to VALUE for `target`. Results show one column per line; the first line is the one Results and History sort by.

With several lines, a run replaces the best only if it is at least as good on every line and better on one. A run better on one line but worse on another doesn't: neither is better than the other. Every extra line makes improvements rarer, so keep to the goals you need.

[[diagram:pareto]]

### Named values and saved targets

`let NAME = VALUE` names a value for the lines below it: `let weight = 0.5` then `max weight * kmh(car.speed)`. **Save as a target…** keeps the script for every map, as a tile of its own beside the built-in ones, and asks which of the numbers it names you want to change each time you use it (a number box, or a slider between two values, with a unit); the others stay fixed, as written. The bin on a saved tile, under the pointer, deletes it (after asking). Picking the tile shows its inputs; **Its script** shows the script. Changing an input changes its `let` line, so the script is always what the search runs.

## Conditions {#conditions}

Rules every result must follow, one per line: `kmh(car.speed) > 300`, `car.cps >= 3`, `input.brake = 0`. They work tick by tick: a tick where a rule fails doesn't count for the target, however good it is. A run with no tick where they all hold has no score.

Conditions keep the search away from runs you don't want (losing too much speed, taking the wrong route). But a condition the base doesn't meet yet is all-or-nothing: until one attempt meets it, the search has nothing to climb. Use them to fence the search in, rarely to ask for something new.

`car.prev.` reads any car or wheel value as the previous tick left it: `car.wheels.frontleft.groundcontact = 1 and car.prev.wheels.frontleft.groundcontact = 0` holds on the tick that wheel lands. Combine rules on one line with `and` (`&&`) and `or` (`||`); `and` goes before `or`, and brackets group. `#` and `//` start a comment; `/*` and `*/` close off a comment over several lines. The Properties and functions list shows every name (click its header to fold it to one row); the telemetry (race view) uses the same language, so you can watch a value before you write a rule on it.

The map's triggers can be named in rules too: `inside(box1)` is true while the car is in Box 1, and `distance(car.position, shape1) < 2` keeps it within 2 m of Shape 1 (see Triggers above).

A rule can also cover a stretch of the race instead of the ticks that count. Start the line with `always` or `once` and the stretch in race seconds:

- `always 2.0-4.5: car.wheels.frontleft.groundcontact = 1` must hold on every tick from 2.00 s to 4.50 s;
- `once 3-5: inside(box1)` must hold on at least one tick between 3 and 5 s.

A run that breaks one of them has no score, however good its target. Runs are followed to the end of the last stretch, even past the target's own window. The base run's ticks before the first change are judged once, before the search starts; when they already break an `always` rule, the search says so instead of starting. The live check under the race view says, for the shown run, whether each one holds (or when it failed, or when it was met). They work with every engine (CPU, GPU, approximate physics), except Tree search on the CPU, which doesn't take them yet.

**Save as a condition…** keeps the rules for every map, with inputs as for a saved target (`let` values shown as fields or sliders). **+ Saved condition** adds one: it goes into the rules as a block from `#: Name` to `#:`, and shows above them as a chip; a click on it shows its inputs, × takes it out. Being part of the rules, it goes wherever they go (codes, other machines, History).
