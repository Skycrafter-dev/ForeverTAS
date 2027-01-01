# GPU Search Limits

Manual sample counts and automatic calibration share memory, occupancy and grid
planning. Every session starts at one candidate, measures
the baseline and checks the requested simultaneous count before growing storage.
ForeverValidator says what a session holds: a fixed part, so much for each
candidate, and scratch memory for each candidate that runs at once (never more
than the card runs). The checks count exactly that, with the margins below.
Where it does not, a disposable two-candidate probe separates
fixed scene storage from candidate storage; its winner is never published and
the real search retains its original candidate sequence and attempt count.
Probe work is not an attempt.
ForeverValidator also says what the session would hold at 1, 2, 4, ...
candidates; a session that grows needs the difference free, not the whole: when
its larger buffers do not fit beside the present ones, those are freed first
(and made again at the old size if that fails).
Remaining attempts are applied before reservation. A manual count that does
not fit is lowered to what does (the attempts and their order stay the same).

Limits are refreshed before every dispatch and promoted-baseline recreation.
CUDA/HIP search buffer allocations also check available memory before
allocation, preserving 15% of the heap (where other programs hold most of the
card: a quarter of what is free and what the searches hold, at least 64 MiB),
with a further 15% allowance on each requested allocation. The planner's own
check before a dispatch keeps the larger of 512 MiB or 6%, but never more than
that, and only for memory a batch would newly take: a size that already ran in
the session as it is takes nothing more and always runs, however little other
programs leave.

NVIDIA's driver also takes a stack for every thread the card can hold, as large
as the largest kernel launched so far wants it, and keeps it: about 0.4 to
1.1 GB on an RTX 5060, for one attempt as for many. ForeverValidator takes the
fast kernel's before the first batch, so that batches are sized by what is left,
and lets the other kernel do the work where less than 128 MiB would stay beside
it. HIP takes scratch memory for the threads that run instead.

A search needs room for 64 attempts at once (fewer when so few are asked for).
Where the card has less at the start, the search ends at once and says how much
its programs take and how much has to be free. What was measured with ForeverTAS
0.5.2 on an RTX 5060 (8 GB) on a Stadium map, while another program really held
the rest of the memory, batches chosen by calibration, in attempts/s:

| Free | velocity | with a condition, first search | with a condition, after another search | finish time |
| --- | --- | --- | --- | --- |
| 1,400 MiB | 842,000 | 62,000 | 62,000 | 262,000 |
| 1,000 MiB | 89,000 to 123,000 | 16,000 | 95,000 | 39,000 |
| 850 MiB | 72,000 to 76,000 | 8,100 | 57,000 | 39,000 |
| 700 MiB | 9,400 to 9,600 | 1,900 | 10,000 to 12,000 | 5,500 |

Velocity, condition and finish time searches gave the same results with 850 to
1,400 MiB free as on the whole card (compared in batches of 4,096). Maps with stunts or scripts take larger
stacks and so need more; a search that finds too little says so. On an RX 9070 XT
that an earlier build of 0.5.2 was told had 8 GB with 1.0 GB free (nothing was
filled), searches for velocity, distance, finish time, stunts, with a condition
and on a map with scripts all ran.

A batch the card's memory does not hold (other programs took memory, a
promoted baseline needs more per candidate) never ends the search: the maps
kept for later searches are dropped once, and batches become the largest that
fit. Sessions measured so far give each session's memory (the line through the
smallest and the largest), so a session made again (promoted baseline, a best
from another device; it takes over the closed one's memory, under the same check
as if that had been freed) starts at the largest size that fits by that measure, up
to the calibrated or chosen size (after waiting up to 250 ms for the closed
session's memory, which AMD's driver counts as free a moment later). While
batches are smaller than chosen, the free memory is looked at every 2 s and
the session grows in place when larger batches fit again. A
refused size steps down 3% at a time, not below the size that fits with 15%
on the whole session; without measurements, 3% for ten refusals, then twice
as much each time (up to half). FV reports a session the card cannot hold as
an allocation failure.

A calibration that was refused a size for memory goes on once there is room for
twice the size it chose (looked at after 2, 4, 8 ... 64 s); what it chose with
too little memory is not remembered for later searches. A session that finds no
memory for the fast kernel tries again for up to 2 s before its first batch
(others often take memory for a moment only) and then every 2 s between
batches, the slow kernel doing the work until then.

A batch that runs out of memory while it runs (a map's scripts ask for more)
may leave its session without a buffer: that session never runs again. Another
one is made for the same attempts, as large when the maps kept for later made
room, else half as large, and it may grow again after a minute. When a session has to be made again and fewer
than 64 attempts fit beside what other programs hold, the search says so
(`WaitingForGpuMemory`), waits up to two minutes for room and then ends with
an error; Stop ends the wait and keeps the best.
`tests/gpu_memory_fault_tests.cpp` runs all of this on a pretend card.

ForeverValidator runs each batch's timelines in GPU launches of about 30 ms
(its `launchMilliseconds`: each launch runs the candidates on
for that long, the next resumes them, with the same results; a block of threads
that the card starts late has only what is left of that time): a card that also
shows the desktop draws between two
(AMD on Windows draws nothing during one), no launch comes near the 2 s after
which Windows resets the driver, and Stop takes effect within a launch. The
longest seen on an RX 9070 XT were 31 to 35 ms on 24 maps, up to 41 ms on a very
large one, and once in a finish-time search the launch that finds the exact
times of its first finishes, 52 to 99 ms.

On Linux with a connected display, a HIP search leaves roughly one eighth of
each detected AMD card's compute units available for drawing. This is separate
from the batch-size limits below. Headless systems keep all units. ForeverTAS
does not override a user-set `HSA_CU_MASK`, or guess device indices when
`ROCR_VISIBLE_DEVICES` or `HIP_VISIBLE_DEVICES` is set.

On AMD, a kernel whose scratch memory has a size known to be slow or to hold
the card must not run. Every kernel has one size. ForeverValidator's build gives
those that would have an unsafe one a slightly larger one
(`tools/hip_scratch_sizes.py`, after each HIP file is compiled), the release
check (`packaging/release/verify_hip_targets.py`) refuses the build when one is
unsafe or not fixed all the same, and
before a session starts ForeverValidator asks the driver for the sizes and
does not launch a kernel whose size is unsafe (`hip_scratch_guard.h`).

A search keeps a table of the map on the card (what is near each block of
it): at most 768 MB and an eighth of what is free, a third of that for its
fixed part, or none. It grows with the places that
attempts reach, and is made anew when full, a part of it before each launch, in
launches of about 8 ms. It is faster than the other way (lists made for each
launch) in some searches and slower in others, so a search measures both, launch
by launch in turns, and keeps the faster (`core/core_way.h`): on NVIDIA it
begins with the lists and measures after 4 s, on AMD, where the table mostly
wins, it begins with the table and needs about two batches. It
measures again later. The results are the same either way. The table of the last map stays for the next session and is given up as
soon as an allocation finds too little memory; a session whose batches grow
gives its own up when they find too little beside it (it counts as free memory
where the batch size is chosen).

On a card with the display watchdog (CUDA says when it has one; every HIP card
is taken to have one), batches get smaller if one launch still runs longer than
1 s on Windows (2.5 s on Linux). ForeverTAS does not otherwise limit a batch's duration.

A GPU whose driver reset it answers with garbage: the search ends and says so,
and the GPU is not used again until ForeverTAS starts again (as after a CUDA
error that every later call repeats). Cancellation is not hard GPU preemption
and cannot recover a wedged driver.

For testing: `FOREVERTAS_GPU_LAUNCH_MS=0` runs a batch's timelines in one
launch, `FOREVERTAS_GPU_SLICE_TICKS=N` in slices of N ticks,
`FOREVERTAS_GPU_WATCHDOG=1`/`0` as if the card had the watchdog or not.
