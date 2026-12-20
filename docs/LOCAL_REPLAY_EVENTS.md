# Local replay references and numeric speech

Local Command Mode resolves real events in the currently selected replay.
It does not require the user to remember a timestamp or a target ID.

| Say this | Native meaning |
| --- | --- |
| “Go at checkpoint time” / “Go to when it picks up the checkpoint” | The actual recorded checkpoint pickup; seek immediately if the run has exactly one. |
| “Go to checkpoint one” | A pickup for that displayed checkpoint number; repeated matches are not silently reduced to the first. |
| “Just before the last checkpoint” | One native 10 ms seek tick before the last actual pickup, excluding Finish. |
| “Move to half a second before the next checkpoint” | Subtract 500 ms from the next pickup after the playhead at the time of the request. |
| “Go to the finish line” | Seek to the frame containing a recorded or sampled finish. An unfinished replay has no finish reference. |

A reference with multiple possible pickups asks one short question. A reply
such as “second one” works only while that same candidate list is pending
and bound to the same run, tab, setup and base revision. It uses the offered
order, not a guessed checkpoint number. A replaced run, changed choice list,
cancel, expiry or out-of-range time does not seek. If a race is playing,
a relative choice refers to the original playhead and does not drift as
the cursor animation finishes. The native frame bound comes from sampled
frames, not the longer simulation horizon. Finish keeps its exact native
clock when available (for A12, 19.099 s), separate from the seek frame
(19.090 s).

## Why a second offline transcript

A constrained recognizer could turn “thirty ticks” into a confident “three
ticks”. Standalone navigation and numeric changes now require the independent
local recognizer to agree on the **typed** action, amount and unit before they
can be acted on. This includes bare Step/Seek, so dropping a spoken qualifier
cannot turn it into a valid default. More English integers are genuinely
represented, and acoustically adjacent non-actions such as “go to take
thirty” compete in the short graph. Limited, anchored spelling equivalences
only enter the independent witness for familiar sound confusions; they
are not general fuzzy actions. Unsupported units, a conflicting amount
or ambiguous audio do not move or edit anything. Existing review for
sensitive operations is unchanged. No general confirmation click is
introduced for unambiguous navigation.

## Reproducible checks

The replay-event CTest exercises source provenance, relative offsets, missing
and ambiguous events, and stale-run rejection. The normal local-control
viewer integration contains two synthetic pickups in a loaded test scenario,
uses the real typed and guided LocalControl handlers, demonstrates a live
clarification and verifies cancellation, changed scope and unchanged settings.

On the workstation the stock A12 guide was also exercised with a native
offscreen fixture and an actual Kokoro PCM command via LocalVoice (no
microphone or GPU). “Go to when it picks up the checkpoint” reached the
selected run's native 6.380 s tick. The exact/previous/last pickup, playback
pin, physical range bounds and distinct 19.099 s finish clock were checked
through the real controller. These checks cover named native capabilities
and scoped English speech, not all subjects, units or app screens. A
short ambiguous “tick three” can still be refused instead of guessed.
