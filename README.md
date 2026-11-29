# ForeverTAS

## Get ForeverTAS

Download the [Windows installer](https://github.com/Skycrafter-dev/ForeverTAS/releases/latest/download/ForeverTAS-Windows-Setup.exe)
or [Linux AppImage](https://github.com/Skycrafter-dev/ForeverTAS/releases/latest/download/ForeverTAS-Linux.AppImage).
One download per system, for every computer: at start, ForeverTAS downloads
the GPU module for its NVIDIA or AMD card by itself. See
[installation and updates](docs/UPDATES.md).

ForeverTAS is the TAS client for
[ForeverValidator](https://github.com/Skycrafter-dev/ForeverValidator).
ForeverValidator remains the source of truth for deterministic physics
and replay validation, used through the PhysicsSandbox API.

```text
ForeverTAS -> PhysicsSandbox -> ForeverValidator physics
```

## Dependency

CMake `FetchContent` pins ForeverValidator to an exact commit (its `GIT_TAG`
in `CMakeLists.txt`). The embedded build disables the
ForeverValidator CLI and tests and links its native asset adapter and core
simulation library.

## Build

The pinned preset provides a reproducible build from the exact public
ForeverValidator commit:

```sh
cmake --preset pinned
cmake --build --preset pinned
ctest --preset pinned
```

For day-to-day development, create `CMakeUserPresets.json` from
`CMakeUserPresets.json.example` once and set
`FETCHCONTENT_SOURCE_DIR_FOREVERVALIDATOR` to the local ForeverValidator
checkout. This file is ignored because its path is machine-specific. The local
preset has its own build tree and always uses the current Validator worktree,
including uncommitted changes:

```sh
cmake --preset local-validator
cmake --build --preset local-validator
ctest --preset local-validator
```

The committed dependency hash only needs to change when ForeverTAS deliberately
adopts a tested ForeverValidator revision. Use the pinned preset as the final
pre-push check.

## Desktop application

Build and launch the Qt 6 Quick application:

```sh
./build/local/bin/ForeverTAS
```

Select an installed TMUF `Packs` directory and either a replay or standalone
`Challenge.Gbx`, enter a base input script, choose an evaluation target,
assemble an ordered list of input modifier passes, then start the basic search.
The Browse buttons always open the operating system's file picker rather than
a Qt-provided dialog.
The [condition and custom-target reference](docs/CONDITIONS.md) includes setup,
preflight diagnostics, every supported property and alias, units, and context.
Both editors show an always-visible Properties and functions tree whose search
follows the word at the caret. The reference is generated from the same
catalog used by the parser and checked by the test suite.
The selected file supplies the map and scenario; only the editable script
supplies the player-control baseline. **Extract inputs to script** is available
for replays and imports their controls when that is the desired starting point.
The application persists paths, the script draft, selections, pass
order, the user-owned **Search end** (simulation horizon), and every option-owned
configuration with the platform-native Qt settings store. That horizon bounds
search and CPU/GPU execution; commands after it remain editable but unexecuted.
The viewer's **Preview extent** is a separate saved value that starts at the
search end and only changes when you edit it; it bounds base, history and best
previews, never the search. **Extend search** explicitly raises the bound to
include the configured endpoints, including the input-to-simulation tick offset.
It never shortens a manually chosen horizon. Modifier time windows that extend
past the search bound are otherwise limited to the last executable input tick.
Modifier seeds are
randomized and persisted on each Start by default; disabling that option
preserves the entered seeds for reproducible reruns. Search, map loading,
validation, and physics
stay in C++; QML presents the controls and Race Viewer.

With autorestart Off, the search runs indefinitely on a worker thread after
Start is pressed. Duration (`HH:MM:SS`) and Attempts modes instead save each
completed cycle and begin a fresh search from the original input script. An
attempt is one mutation, including an individual member of a GPU batch; the
duration threshold is checked after a completed attempt or batch. Seeds change
between cycles only when seed randomization is enabled. **Start the timer at
the first valid run** makes a Duration count from each cycle's first run that
meets the target and the conditions (a cycle with none goes on until one is
found). **Also restart when the best reaches** ends a cycle as soon as a run
found in it reaches a value of the target's result (as the Results table shows
it: km/h, seconds or m:ss.cc, metres); the cycle is saved and the next one
starts. Each search creates a session under
`Documents/ForeverTAS/Scripts/Autorestarts/<map>/<session>/` (or the folder
chosen under **Save results to**; **Open** opens the session of the row
chosen in History) with atomic input-script and metadata files for every saved cycle.
**File name** names each cycle's input script: `{map}`, `{restart}`, `{date}`,
`{time}` and `{result}` (the result the target ranks by) are filled in, and an
empty name gives `restart-000001.txt`. Stop saves the
current cycle, and save failures stop the search with an error. **Sound on
improvement** plays a short chime on each search's (and each cycle's) first
improvement, or on every one; it uses SDL's audio. The History
panel lists every restart of every TAS on the map, with its result, its gain
on the base it searched from, its TAS, tab, search and restart (sortable,
filtered on this TAS first); selecting a row previews its inputs, and Copy
copies that script (docs/TABS.md, "The History and TASes panels").

Each iteration applies the configured modifier passes in order, preserves the
script-derived input prefix before the mutation branch exactly, normalizes only
the mutable suffix, and evaluates it with the selected target. Whenever a new
global best is found, its copy-ready input script is shown immediately.
The optional **Build on each new best** mode turns the search
into iterative refinement: after an improvement, later mutations start from
that best input sequence instead of the original script-derived baseline.
Attempts, attempts per second, elapsed time, and time since the last
improvement continue refreshing while the search runs. Pressing Stop
finishes the current
iteration, restores the global best, then performs one fresh canonical
simulation and records one viewer sample per physics tick. The completed Best
run is added to the Race Viewer only after that Stop-triggered sampling pass.
While stopping, Abort cancels at the next simulation checkpoint and saves the
last completed best evaluation without final sampling. It cannot preempt a hung
GPU driver call; interrupted candidates are never promoted into saved results.
GPU searches verify changed winners on optimized CPU before publishing them;
backend metric disagreement is an error. Winner reconstruction, live and final
trajectories, input previews, and stored-run rebuilds always use optimized CPU,
regardless of the selected backend for bulk search attempts. The separate
reference-engine Code debugger is diagnostic, not a search preview. Viewable
input-backed runs keep physics snapshots at one-second
intervals, so edits and Preview extent changes resume from the latest valid
snapshot rather than replaying the whole run from zero.

Input scripts are limited to 1,048,576 commands and 128 MiB. Baselines include
structural events in that event limit; GPU pipelines also account for events
added by every modifier. Exceeding a limit reports an error rather than truncating
controls. Reduce input density or insertion/deformation settings to continue.

Time windows offer an explicit Until search end
mode that follows the configured search end. At time preserves literal
zero and retains the last fixed end when switching modes. Modifier windows use
the last input tick that can affect that horizon.
Time-window editors accept integer milliseconds, explicit `ms`, decimal seconds
such as `3.82 s` or `3.82`, and clock values such as `1:00.01`. A comma decimal
separator is also accepted. Values must align exactly to 10 ms; no rounding is
applied to typed input. The shared time-display preference does not change the
meaning of bare integers (always milliseconds) or the stored millisecond keys.

The optional Conditions script filters which simulated ticks are eligible for
the selected evaluation target. Each non-empty line is an ANDed comparison;
it supports the BfV2 car, previous-car, wheel, and search-state variables,
arithmetic, `kmh`, `deg`, `distance`, `time_since`, and external target values.
If the baseline never satisfies the script, its evaluation is intentionally
empty and the first satisfying mutation outranks it regardless of target
score. Conditions never change simulation, inputs, or the target's ranking
rule.
Analog script and iteration inputs use the exact signed integer state range
`[-65536, 65536]`; normalized decimal UI settings are quantized once when
parsed. User-facing input timeline settings are zero-based: `0 ms` selects the
first actionable input, which is simulation time `10 ms` at 100 Hz. Absolute
setting keys ending in `TimeMs` are translated by one physics tick exactly once
when a registry creates a simulation component; stored values and relative
durations remain user-facing.
Built-in targets cover precise finish time, stunt points by a chosen deadline,
cuboid entry time, velocity, point distance, weighted pose error, and **Time**:
the first moment all Conditions are true, made as early or as late as
possible. The stunt
target observes only the chosen deadline because the score is monotonic.
The Custom target accepts one `min EXPRESSION`, `max EXPRESSION`, or
`target VALUE EXPRESSION` directive per line, with `#` comment lines and a time
window. Expressions share the Conditions parser's supported car-state variables
and functions. Each objective keeps its best value over the window; a run wins
only when at least one objective improves and none worsen. Custom targets
use attempt-ordered Pareto selection on serial CPU, multi-threaded CPU, CUDA,
and HIP. GPU scripts support up to 16 objectives and 256 total
expression instructions; a larger script reports an explicit configuration
error. GPU nominees are accepted only after an optimized-CPU metric check.
Volume-entry targets are managed as a persistent named cuboid collection. The
selected cuboid is the active brute-force target; the evaluation panel can add,
duplicate, remove, rename, and directly edit every cuboid or focus the viewer
camera on it. Camera and car placement buttons move the selected target to the
current rendered camera or simulated car position. Every cuboid is visible in
both viewer renderers, and the selected one exposes color-coded 3D axis bars
for movement plus endpoint handles for resizing. Targets are occluded by map
geometry by default; the global draw-through toggle makes them visible through
blocks when desired.
Custom polygon volumes share the same shape-target menu. A target stores a
drawing plane, editable 2D vertices, and an independent extrusion depth. Users
can select an axis plane in the viewer, redraw the polygon directly against
that plane, drag its vertex and depth handles, edit the same values in the
settings list, and focus the camera on the finished prism. The selected custom
volume has the same camera and car placement actions and is evaluated exactly
by the Reference and optimized CPU backends; the UI
reports that CUDA is unavailable rather than substituting an inexact cuboid.
Pose targets are managed as a persistent named collection of complete car
positions and orientations. The selected pose is the weighted pose-error goal
for every brute-force backend. Users can add a pose from the viewer car,
duplicate, remove, rename, and edit it in the evaluation panel, or translate
and rotate it with color-coded handles on its visible car model in either
viewer renderer. **Position from** and **Rotation from** take each from the
camera or the car on their own; with **Car also sets the time window**, the
Car buttons also set the time window's start and end to the car's time. The
Focus action frames the selected pose in the camera.
Precise finish search ranks the inclusive upper bound of ForeverValidator's
one-nanosecond transition bracket and displays all nine fractional digits.
Built-in modifiers cover input changes, smooth steering
deformation, input insertion, input deletion, and random steering.

The multi-threaded CPU backend assigns a disjoint mutation sequence to each
worker. Every worker owns an independent optimized-CPU simulation, while live
metrics and best results are reduced into one deterministic aggregate. The
worker count is configurable and persists between sessions.

The complete visible settings pane owns vertical wheel scrolling, including
areas occupied by sliders, dropdowns, and the best-input preview. Nested
controls do not capture wheel input from the pane.

Map loads are serialized and transactional. The currently rendered scene stays
attached while a replacement replay's geometry and car shape are read, then the
scene is swapped only after the new map is complete. Loading a map does not
advance or publish the replay timeline. Timeline controls remain disabled until
a completed search adds the `Best` run.

The Race Viewer stores named search-result runs. A header selector switches the
active timeline and camera focus between `Best` and future run types, while
every run remains visible as a separate car in the 3D preview. Car colors are
baked into separate flat-shaded vertex-color meshes. Its telemetry overlay is
an editable persisted template: text with values in braces, each an expression
of the conditions' language ([docs/CONDITIONS.md](docs/CONDITIONS.md),
"Telemetry") on the shown run at the shown time, with an optional `:N` for N
decimals, such as `{kmh(car.speed):1}`. The editor shows the same Properties
and functions browser as the conditions, with the telemetry's own names too
(the camera, the run's name, the target's readout).

**File > Compare with a replay** plays another replay of the loaded map (a
world record, say) and shows its run as the comparison car: a car of its own
(pink) with its trajectory, in time with the other runs. It can be selected and
watched like a run, but not driven; it stays while its map is reloaded and
goes with another map. **File > Remove the comparison car** takes it away.

**View > Glass look > Solid panels** fills panels, menus and popups, so the
race view no longer shows through them.

The race view is one live race, as in the game with TMInterface. **Space**
plays the selected run (the base inputs by default); pressing a driving key
while it plays takes over from that tick, steering and gas/brake each on its
own, and the race goes on live at 100 Hz. Paused, the driving keys do
nothing. **Delete** plays the base inputs again from the start and **Enter**
or **Backspace** respawns. **R** held rewinds; **D** / **F** step one tick
back / forward while paused (forward steps the race being driven, with the
keys held); **Q** / **E** (A / E on AZERTY) go slower / faster through 1/100,
1/20, 1/5, 1/2, 1, 2, 5, 20 and 50x, for playing, driving and rewinding
alike. **F1-F4** load and **Shift+F1-F4** save savestates.

After a rewind, a timeline seek or a savestate load, a race that had been
driven before that moment is driven on from there; one rewound to before its
first takeover plays its inputs again (with takeover still possible). Every
race driven from a takeover is kept in the **Attempts** panel (newest first,
the 30 latest), each with where it was taken over and how far it got; a click
watches one from two seconds before its takeover, and **Keep** makes it the
base inputs (**Undo keep** brings the previous ones back). The keys, and how
many savestates there are, are set in **Edit > Preferences > Controls**;
the first launch picks them for the keyboard layout (A / E on AZERTY). Losing keyboard
focus releases held controls.

**Copy current race** in the base-input section replaces the search input with
the selected viewer run through its current timeline position. Events after
that position are deliberately excluded, so a partial manual or scripted run
can become the exact starting point for the next search.

**Save trajectory** (or `Ctrl+S`) simulates the current base-input script and
adds its exact path to the 3D viewer as a persistent reference for the loaded
map. Semantically identical scripts are deduplicated, so repeated saves do not
stack duplicate paths.

While a search is running, each auto-restart keeps one preview in the viewer:
its latest improvement, shown as a colored trajectory and a car that follows
playback. A newer improvement replaces its restart's preview. The current
restart is drawn brightly and earlier restarts are dimmed. All restarts share
two batched trajectory meshes and one instanced car mesh, so many restarts
stay light on the GPU.

The default viewport is the textured Qt Quick 3D renderer. On Qt 6.7 or newer
with ShaderTools, the `Textured (RT)` render mode enables the real-time QRhi
compute renderer with GPU BVH traversal, ray-traced shadows and reflections,
and immediate noise-free output. Qt 6.5 and 6.6 keep the full raster renderer
and omit only that optional mode.

The viewer's **Whiteboard** mode draws directly over either renderer without
replacing the map, cars, targets, or trajectories. Pen strokes, lines,
rectangles, ellipses, and editable vector text are independent movable and
resizable items. Drawing color and stroke size are adjustable, and the eraser
removes pixels only from the selected item. Leaving whiteboard mode restores
normal 3D camera interaction while keeping the overlay visible.

**Place** turns the current overlay into a static whiteboard plane at the
current camera angle. The Drawings list restores each saved viewpoint, toggles
that plane for the current map without deleting it, and keeps multiple
map-specific drawings across application sessions. Complete drawing sets can
also be exported to, or imported from, a location selected with the native
file picker.

## Run codes and settings codes

A **run code** is a map and a run as one line of text: about 1,100
characters for a typical run, so seven in ten fit a 2,000-character chat
message; longer ones are shared as an attached text file. It holds everything the
physics reads: every block in map order with its direction, position and
placement, the map's identifier, name, author, environment, vehicle,
decoration, size, play mode, laps and stunts time limit, the block stock of a
puzzle map, the validation seed the race starts from, the input commands, and
the result the run reaches (its finish time, or its state at the end of the
search). It leaves out everything the physics does not read: the thumbnail,
ghosts and other recorded cars, skins, mods, custom music, the map's
medal times and comments, and the parts of the file only the game's editor
uses. A rebuilt map is therefore not a file the game opens; ForeverTAS keeps
it in its data folder as `maps/<map UID>.Challenge.Gbx`, and pasting a code
of the same map again reuses it.

A **settings code** is a search setup on its own: the search and its
settings, the passes (with their windows' chains and whether each is on), the
target with its settings (a volume, gate or pose included) and the name of
its shape, the condition script and the simulation horizon. It leaves out
what belongs to the computer: the physics backend, CPU threads, GPU batches
and cards, approximate physics, and autorestart.

Both start with `FT` and end with a check value. Pasting one, or dropping the
text file that holds it, only reads it and shows what it holds; nothing
changes until you confirm. A run code is checked first: the map is rebuilt,
the inputs are replayed on it, and the code is refused if the run does not
reach the result it was shared with. Spaces, line breaks, zero-width
characters and direction marks that chat programs add are ignored; a code
with a character missing, changed or added is refused with what went wrong.
A code is held to hard limits: at most 65,536 blocks, 4,096 block stock
entries and 1,048,576 inputs, names of 4 KiB, condition scripts and setting
values of 256 KiB, a megabyte of text in all, 4 MiB of characters. A code
over one is refused, and so is a settings code with a search, pass or
target this version doesn't have.

**Copying.** Edit > Copy run code (the shown TAS's run) and Copy settings code
(the shown tab's setup); a tab's right-click menu has both for that tab;
Results > Run code copies the current best with its map, History > Run code
(or a row's right-click menu) a History row's inputs, and a TAS's
right-click menu in the TASes panel its base; the Search panel has Copy
settings code.
A run code takes a moment: its run is replayed to its finish. A notice says
what was copied and how long it is; a code over 2,000 characters does not
fit a Discord message, so Discord sends it as a file, message.txt, which
ForeverTAS reads too. A settings code also names the map it was made on.

**Pasting.** Ctrl+V anywhere but in a text field, or Edit > Paste code, reads
the clipboard; dropping a text file (Discord's message.txt, any .txt) or
text on the window does the same, and dropping a replay or a map opens it
like File > Open. Anything that is not a code is refused with the reason. A
dialog shows what the code holds:

- a run code: its map, its inputs and where the run gets to, then the check
  (the map built in memory and the run replayed on it, with a progress bar;
  Cancel stops it; a map of over 16,384 blocks is checked only when you
  click Check, as building it takes up to a minute and gigabytes of memory). Once the run reaches the result it was shared with, it
  opens as a new TAS or as the base of one of the map's TASes that starts
  from the same validation seed (a TAS that starts from another seed would
  not run it the same), in a new tab or this one. A map is everything the
  race reads from it: its blocks and surfaces, its checkpoints, its car and
  its rules (play mode, laps, stunts time limit). The same track as a lap
  race, or with another car, is another map, with TASes and History of its
  own. The map is written to
  ForeverTAS's maps folder only then;
- a settings code: what it sets and what changes in the shown tab (and a
  warning when it was made on another map: a target's place and the windows'
  times are that map's). Apply to this tab changes it; tick Save to TAS too
  to make it the TAS's default setup as well.

**Built-in setups** (the Search panel, or Edit > Built-in setups) are settings
codes that come with ForeverTAS, applied the same way. Each one holds only
what fits any map; set the rest (a point, a box, a window) before starting:

- Start trick: the most speed at 2.1 s from steering inserted, changed and
  deleted in the first 2 seconds (input insertion, existing-event
  perturbation, input deletion). Any map.
- Finish time: the earliest finish, each better run becoming the base. Keeps
  your passes.
- Speed into a box: the fastest entry into your box (the trigger).
- Closer to a checkpoint: the car closest to your checkpoint, measured around
  walls.
- Uberbug: aims the car at your point with base improvement off, so the
  search keeps your setup.
- Nose down (nosebug): the car's nose pointing down (pitch 85°), wherever it
  is and whichever way it faces.

A TAS opened from a run code keeps the validation seed its race starts from
(the map file has none): its searches, on this computer or on room and group
machines, its race view, the simulation debugger and MCP all start from it.

## Install and updates

ForeverTAS is distributed as a Linux AppImage or a per-user Windows installer.
Install or save it once: on later launches, the application checks the latest
stable GitHub release and offers an in-app update when a matching build is
available. macOS is not supported.

See [docs/PACKAGING.md](docs/PACKAGING.md) for local packaging commands,
artifact layouts, signing notes, and clean-machine release checks.
See [docs/UPDATES.md](docs/UPDATES.md) for the update contract and release
checklist.

See `docs/SEARCH_COMPONENTS.md` for the registry, persistence, composition, and
extension contracts.

See `docs/RENDERER.md` for visual-scene extraction, replacement materials,
fallbacks, caching, render modes, and asset ownership.

See [docs/REMOTE.md](docs/REMOTE.md) for searching on other computers: your
own (Colab, Kaggle, a rented GPU) and other people's (groups and the public
pool).
