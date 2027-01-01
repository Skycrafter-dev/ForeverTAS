# Searching

In a numeric field, you can type a calculation like **-65536/2** and press Enter or leave the field.
Use +, -, *, / and parentheses. Calculations use the units shown in the field
(seconds in clock mode); the normal limits still apply.

## Strategies {#strategies}

There are three strategies, chosen in the Search panel: **Basic bruteforce**, **Tree search** and **Adaptive escalation**. All do the same thing at heart: change the inputs with the passes, simulate, remember the best. They differ in what they change in each attempt. Every strategy runs on every backend.

[[diagram:strategies]]

## Basic bruteforce {#basic}

Each attempt applies every pass across its whole window (no segments) and is scored. The simplest.

## Tree search {#tree}

The part of the run the passes change is cut into segments of equal length. Each attempt changes only some segments; the others stay as they are in the run the search starts from (the base, or the best so far with **Build on each new best** on), or get one shared random change (**Other segments**, under **More** with the settings needed less often).

Attempts are made in **trees**: a tree is a group of attempts from the same starting run, each one (a **leaf**) a different choice of which segments change. Leaves that begin the same way share that beginning, which is simulated only once, so each attempt costs less. With **Leaves per tree** at 0, a tree tries every combination of changed and unchanged segments: 2 to the power of the number of segments.

Changing a few segments at a time finds improvements in a long window that changing everything at once would bury: a good change in one place is no longer spoiled by a bad one elsewhere.

## Adaptive escalation {#escalation}

A tree search that changes one segment per attempt while improvements come, doubles the number of changed segments after a number of trees without one (**Trees without improvement before widening**), and goes back to one after every improvement: small careful steps while they work, bigger ones when stuck.

## Rules on the last improvement's car {#last-improvement}

A condition can compare the car with the car of the last improvement: `car.y > last_improvement.y` only lets a run count at a tick where the car is higher than it was when the last improvement scored. Until there is an improvement, the base run's score is the one compared with. Write it as an ordinary condition line: `always` and `once` lines and custom targets can be used next to it, but cannot read `last_improvement` car values themselves.

This works with every strategy, on every backend, and in rooms and groups. Attempts are then accepted strictly in the order of their numbers, so the same setup finds the same improvements on a CPU and on a graphics card. Tree search and Adaptive escalation make no trees for these rules: each attempt picks its own segments to change, and the settings that only shape the trees have no effect. A search on several devices runs its attempts one after the other here, so it is quicker on one device.

## Build on each new best {#promote}

A setting of every strategy. On: once an attempt beats the best, later attempts start from it, so improvements build on each other. Off: every attempt starts from the base inputs; the best is remembered, and nothing builds on it until you **Keep** it. It never changes the TAS's base by itself.

Building climbs fast, but it commits: the search follows the first direction that worked. Off, every attempt is a fresh look around the base, and a tree's unchanged segments come from the base.

### Collecting improvements first {#collect}

With **Attempts before building on the best** above 0, the search does not move to each new best at once. It makes that many attempts from the same run and remembers every improvement it finds. Then the best of them becomes the run the next group of attempts starts from. If a group finds nothing better, the search goes on from the same run.

This helps when the first improvement is often a poor direction: the search compares several before it commits. The price is time, because the attempts of a group do not build on each other. A few thousand attempts is a good first try on a graphics card, and a few hundred on a CPU.

The groups are counted in attempts, so a CPU changes to the best run at the same attempts whatever its speed or its number of threads. Several graphics cards or computers do not wait for each other: each one takes the best run when it reaches the end of a group. **Share the best every** is not used meanwhile.

## Islands {#islands}

With **Build on each new best** on and several threads or graphics cards, each one can follow its own improvements for a while (**Share the best every**, in seconds), then all take the best one found. Threads exploring separately for a time end up in different places; sharing then keeps the best. At 0, every new best is shared at once. Off, there is nothing to share: every attempt starts from the base.

## Devices {#devices}

What simulates the attempts: under **Devices**, a row for this computer's CPU, one for each graphics card ForeverTAS can search on, and one for the other computers in your room and groups (TAS together, groups) when there are some. Tick the ones to use: a tab searches on all its ticked devices at once, and they share their best runs.

- **CPU**: its **Worker threads** (for every tab), and its **Physics engine**: **Optimized**, the usual, or **Reference**, the game's physics as first written, on one thread and several times slower, to check a result.
- **Graphics cards** (NVIDIA, AMD): by far the most attempts per second; **Calibrate** (on at first) picks how many attempts each batch holds; untick it to set the number yourself.
- **Other computers**: which of them search, and what they lend, is set under Edit > Preferences > Remote.

A row's line says how the device is set; while a search runs, how many attempts a second it makes; the arrow at its end opens its settings. A device that can't search here says why.

They all simulate the game the same way and give the same results; they differ in speed, so in how many attempts a search makes. As a safety check, every best a graphics card or another computer finds is simulated again on this computer's CPU before it is shown. Every strategy and target runs on every device.

## Search end {#end}

No attempt is simulated past the search end. Set it just past the moment your target looks at: every tick after it costs time and finds nothing.

**Preview extent** is how far the race view shows your base run, the best runs and History rows; it never limits a search. By default it reaches 3 s after the base's last input, so it follows the base as you add to it; change the time after, or choose **At this time** for a time of the race.

## Several searches at once {#sharing}

Every tab can search at the same time. CPU threads are shared equally between the tabs searching on the CPU; tabs on the same graphics card take turns on it, one batch each. Under Devices, a device's row names the other tabs searching on it.

## Graphics cards {#gpu}

A graphics card runs thousands of attempts at once, in batches. **Calibrate** tries batch sizes for a few seconds the first time a setup runs on a card, and keeps the fastest; later searches and restarts with the same setup start at that size right away. If that size no longer fits (less memory free on the card), it calibrates again. When the card's memory gets short during a search (another program takes some), the search goes on with the largest batch that fits, and back to the full size once the memory is free again.

The GPU module for your card (about 6 to 15 MB) is downloaded from ForeverTAS's releases the first time, and checked before it is used; without the internet, the graphics cards can't search until it is. CUDA needs an NVIDIA card (compute capability 5.0 or later) with an up-to-date driver; HIP needs an AMD Radeon RX 5000 or later; with two AMD cards (or one and integrated Radeon graphics), searches use the stronger one. The Search panel says why a card can't be used.

## Restarts {#restarts}

A search follows its first improvements and can settle on a run that only looks best from where it is. Another search from the same base, with other seeds, often settles somewhere else, sometimes much better.

[[diagram:restarts]]

**Restarts from the base** (in the Search panel) ends each search after a time, after a number of attempts, after a time without a better run, or once its best reaches a value (switch on any of them: the first one reached counts), saves its result in History, and starts again from the base. Each restart gets new seeds when **Randomize pass seeds on Start** is on; off, a restart from the same base repeats the one before. Run it for a while and pick the best restart: many short searches are often better than one long one, as long as each is long enough to get past its first quick improvements.

## Preview {#preview}

**Preview** (Results panel, on by default) shows what a search would try before you start it. A moment after each change to the passes, target, conditions or search, the base run is scored and 16 attempts the passes make from it are tried and scored as the search scores them. Results says the base's score and the best attempt's, and the race view draws the attempts faintly, greener the better: attempts that all look alike mean passes that change too little; none scoring means a target or conditions out of reach. It works on this computer's CPU with exact physics, and waits while the tab searches.

## Setups {#setups}

A setup sets some parts of a tab: its passes, its target (and the target's place and time window), conditions, search, search end or autorestart. Using a setup in a tab replaces those parts and leaves the others as the tab has them: **Finish time** sets the target and the search, and keeps your passes.

**Setups** (Search panel, or the Edit menu) lists yours, then the built-in ones: choose one to use it in the tab shown. **Manage setups** opens the Setups window:

- The list on the left holds your setups, then the built-in ones. **New setup** makes one of yours from this tab's settings, setting every part; **Paste code** makes one from a settings code you copied.
- A setup's parts each have a page: ✓ on a page's tab means the setup sets that part, – that it doesn't. Each page says what using the setup does to that part. Tick or untick **Sets the passes** (and so on) to choose; yours are edited on the page with the panels' own settings, and saved as you go.
- While the window is open, the race view shows the setup's target (move its box, point or pose there), and the tab's own settings and Start wait until you close it (**Close**, or Escape).
- Built-in setups (with a lock) can't be changed: **Make a copy to edit** makes one of yours from it. The eye beside a built-in setup, or **In the Setups menu**, shows or hides it in the Setups menu; hidden ones stay in the window.
- The target's place and time window (its box, point, pose, checkpoint or direction, and the time it looks at) belong to the map they were made on: on another map, a tab using the setup keeps its own.
- A setup's settings code leaves out autorestart and physics, like any settings code.

The built-in setups:

- **Start trick**: the most speed at 2.10 s, from steering inserted, changed and deleted in the first 2 seconds (steering in the first seconds can raise the speed).
- **Finish time**: the earliest finish, building on each new best. It keeps your passes: set their window on the end of the run.
- **Speed into a box**: the fastest entry into your box. Place the box first.
- **Distance to a checkpoint**: the car as close as it gets to your checkpoint, measured around walls. Pick the checkpoint and the window first.
- **Uberbug**: aims the car at your point with **Build on each new best** off, so every attempt stays close to your setup. Place the point first.
- **Nose down (nosebug)**: the car's nose pointing down (pitch 85°), wherever it is and whichever way it faces. Set the window first.
