# GPU Search Limits

Manual sample counts and automatic calibration share memory, occupancy and grid
planning. Every session starts at one candidate, measures
the baseline and checks the requested simultaneous count before growing storage.
Manual CUDA/HIP counts above one also use a disposable two-candidate probe to separate
fixed scene storage from candidate storage; its winner is never published and
the real search retains its original candidate sequence and attempt count.
Probe work is not an attempt.
Remaining attempts are applied before reservation. Manual batches are rejected
with recovery guidance rather than silently partitioned, which could change
promotion and random-sequence semantics.

Limits are refreshed before every dispatch and promoted-baseline recreation.
CUDA/HIP search buffer allocations also check available memory before
allocation, preserving the larger of 512 MiB or 15% of the heap, with a
further 15% allowance on each requested allocation.

A batch the card's memory does not hold (other programs took memory, a
promoted baseline needs more per candidate) never ends the search: the maps
kept for later searches are dropped once, and batches become the largest that
fit. Sessions measured so far give each session's memory (the line through the
smallest and the largest), so a session made again (promoted baseline, a best
from another device) starts at the largest size that fits by that measure, up
to the calibrated or chosen size (after waiting up to 250 ms for the closed
session's memory, which AMD's driver counts as free a moment later). While
batches are smaller than chosen, the free memory is looked at every 2 s and
the session grows in place when larger batches fit again. A
refused size steps down 3% at a time, not below the size that fits with 15%
on the whole session; without measurements, 3% for ten refusals, then twice
as much each time (up to half). FV reports a session the card cannot hold as
an allocation failure.

Exact physics runs each batch's timelines in GPU launches of about 30 ms
(ForeverValidator's `launchMilliseconds`: each launch runs the candidates on
for that long, the next resumes them, with the same results): a card that also
shows the desktop draws between two
(AMD on Windows draws nothing during one), no launch comes near the 2 s after
which Windows resets the driver, and Stop takes effect within a launch.

On Linux with a connected display, a HIP search leaves roughly one eighth of
each detected AMD card's compute units available for drawing. This is separate
from the batch-size limits below. Headless systems keep all units. ForeverTAS
does not override a user-set `HSA_CU_MASK`, or guess device indices when
`ROCR_VISIBLE_DEVICES` or `HIP_VISIBLE_DEVICES` is set.

On a card with the display watchdog (CUDA says when it has one; every HIP card
is taken to have one), batches get smaller while one launch still runs longer
than 1 s on Windows (2.5 s on Linux; for approximate physics on AMD under
Windows, which draws nothing during a launch, 100 ms): approximate physics
runs a whole timeline in one launch, so its batches start at 1024 and grow
while they stay well under that. ForeverTAS does not otherwise limit a
batch's duration.

A GPU whose driver reset it answers with garbage: the search ends and says so,
and the GPU is not used again until ForeverTAS starts again (as after a CUDA
error that every later call repeats). Cancellation is not hard GPU preemption
and cannot recover a wedged driver.

For testing: `FOREVERTAS_GPU_LAUNCH_MS=0` runs a batch's timelines in one
launch, `FOREVERTAS_GPU_SLICE_TICKS=N` in slices of N ticks,
`FOREVERTAS_GPU_WATCHDOG=1`/`0` as if the card had the watchdog or not.
