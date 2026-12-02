# Searching

## Strategies {#strategies}

There are three strategies, chosen in the Search panel: **Basic bruteforce**, **Tree search** and **Adaptive escalation**. All do the same thing at heart: change the inputs with the passes, simulate, remember the best. They differ in what they change in each attempt. Every strategy runs on every backend.

[[diagram:strategies]]

## Basic bruteforce {#basic}

Each attempt applies every pass across its whole window (no segments) and is scored. The simplest.

## Tree search {#tree}

The part of the run the passes change is cut into segments of equal length. Each attempt changes only some segments; the others stay as they are in the run the search starts from (the base, or the best so far with **Build on each new best** on), or get one shared random change (**Other segments**).

Attempts are made in **trees**: a tree is a group of attempts from the same starting run, each one (a **leaf**) a different choice of which segments change. Leaves that begin the same way share that beginning, which is simulated only once, so each attempt costs less. With **Leaves per tree** at 0, a tree tries every combination of changed and unchanged segments: 2 to the power of the number of segments.

Changing a few segments at a time finds improvements in a long window that changing everything at once would bury: a good change in one place is no longer spoiled by a bad one elsewhere.

## Adaptive escalation {#escalation}

A tree search that changes one segment per attempt while improvements come, doubles the number of changed segments after a number of trees without one (**Trees without improvement before widening**), and goes back to one after every improvement: small careful steps while they work, bigger ones when stuck.

## Build on each new best {#promote}

A setting of every strategy. On: once an attempt beats the best, later attempts start from it, so improvements build on each other. Off: every attempt starts from the base inputs; the best is remembered, and nothing builds on it until you **Keep** it. It never changes the TAS's base by itself.

Building climbs fast, but it commits: the search follows the first direction that worked. Off, every attempt is a fresh look around the base, and a tree's unchanged segments come from the base.

## Islands {#islands}

With **Build on each new best** on and several threads or graphics cards, each one can follow its own improvements for a while (**Share the best every**, in seconds), then all take the best one found. Threads exploring separately for a time end up in different places; sharing then keeps the best. At 0, every new best is shared at once. Off, there is nothing to share: every attempt starts from the base.

## Backends {#backends}

What simulates the attempts (**Physics backend**):

- **Reference**: the slowest; runs every environment.
- **CPU Optimized**: one CPU thread, fast; made for Stadium.
- **CPU Multi-threaded**: CPU Optimized on every worker thread; the usual choice without a graphics card.
- **CUDA** (NVIDIA) and **HIP** (AMD): the graphics card, by far the most attempts per second.
- **GPU**: the cards ticked below it, together, when the computer has more than one.

They all simulate the game the same way and give the same results; they differ in speed, so in how many attempts a search makes. As a safety check, every best a graphics card finds is simulated again on the CPU before it is shown. Every strategy and target runs on every backend, except the **Gates** target: CPU backends with exact physics only (Start says so otherwise).

## Search end {#end}

No attempt is simulated past the search end. Set it just past the moment your target looks at: every tick after it costs time and finds nothing.

## Several searches at once {#sharing}

Every tab can search at the same time. CPU threads are shared equally between the tabs searching on the CPU; tabs on the same graphics card take turns on it, one batch each.

## Graphics cards {#gpu}

A graphics card runs thousands of attempts at once, in batches. **Calibrate** tries batch sizes for a few seconds the first time a setup runs on a card, and keeps the fastest; later searches and restarts with the same setup start at that size right away. If that size no longer fits (less memory free on the card), it calibrates again.

The GPU module for your card (about 6 to 15 MB) is downloaded from ForeverTAS's releases the first time, and checked before it is used; without the internet, the graphics card backends stay unavailable until it is. CUDA needs an NVIDIA card (compute capability 5.0 or later) with an up-to-date driver; HIP needs an AMD Radeon RX 7000 or 9000. The Search panel says why a card can't be used.

## Restarts {#restarts}

A search follows its first improvements and can settle on a run that only looks best from where it is. Another search from the same base, with other seeds, often settles somewhere else, sometimes much better.

[[diagram:restarts]]

**Autorestart** ends each search after a time or a number of attempts (or once its best reaches a value), saves its result in History, and starts again from the base. Each restart gets new seeds when **Randomize pass seeds on Start** is on; off, a restart from the same base repeats the one before. Run it for a while and pick the best restart: many short searches are often better than one long one, as long as each is long enough to get past its first quick improvements.

## Built-in setups {#setups}

Ready-made passes, target and search for common jobs, on any map. Some leave one thing to set first; the list says which.

- **Start trick**: the most speed at 2.10 s, from steering inserted, changed and deleted in the first 2 seconds (steering in the first seconds can raise the speed).
- **Finish time**: the earliest finish, building on each new best. It keeps your passes: set their window on the end of the run.
- **Speed into a box**: the fastest entry into your box. Place the box first.
- **Closer to a checkpoint**: the car as close as it gets to your checkpoint, measured around walls. Pick the checkpoint and the window first.
- **Uberbug**: aims the car at your point with **Build on each new best** off, so every attempt stays close to your setup. Place the point first.
- **Nose down (nosebug)**: the car's nose pointing down (pitch 85°), wherever it is and whichever way it faces. Set the window first.
