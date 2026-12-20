# Set modifier windows by a native replay event

For an active tab with a selected run, try:

- “Set the input modification window from half a second until it picks up the checkpoint.”
- “Set enabled pass windows from five hundred milliseconds to the next checkpoint.”
- “Make the input modifications from zero point five seconds to the checkpoint pickup time.”
- “For steering-writing passes except the first matching one, set the window from half a second before the next checkpoint to the checkpoint.”
- “For passes that modify steering inputs, set the window from just before the first checkpoint to that checkpoint.”
- “Set pass windows from half a second until the first checkpoint, then go to the window end.”
- “For steering-writing passes except the first matching one, set the window from half a second before the next checkpoint to the checkpoint, then go to the window start.”

Without a named filter the common window applies to all currently enabled
modifier passes. A scoped phrase filters by the actual registered input
channel and whether the pass reads or writes it. The optional “except the
first matching one” removes the first matching configured row in setup order,
including disabled rows in that matching order; disabled rows are never
changed. The ordinary pass selection and atomic window write use the same
verified row identities. A standalone window edit never moves playback.
Neither form edits inputs, enables a disabled pass, changes the search
horizon or strategy/target/condition, or starts a search.
A typed command has the same preconditions. With explicit local auto-run
Voice, a clear final utterance can apply without a confirmation dialog.

## Binding and visible behavior

The start can be an explicit 10 ms-aligned clock value, “the start”, or a
time relative to a real replay event, such as half a second before the
next pickup. Seconds, milliseconds and integer ticks are not interchangeable.
When an earlier endpoint has already named a specific occurrence, “that
checkpoint” or “the checkpoint” as the end refers to **that same
occurrence**, not another matching ordinal. The end uses the active replay's native pickup/finish
references, not map geometry or nominal search end. “Next” is relative to
the displayed playhead at the start of the command. The first, last,
numbered, relative-offset and explicit finish forms use the same domain
as [replay navigation](LOCAL_REPLAY_EVENTS.md). A bare checkpoint with
several pickups cannot resolve; specify a unique event and restate the
complete window. A Finish is not a pickup. Missing, stale, out-of-bounds,
non-tick or reversed intervals change nothing.

Both transcripts must independently agree on the complete pass filter,
exclusion and exact time references. An unreliable or corrected utterance does not apply just the
part it understood. Normal local recognition is offline. In guided mode
the actual selector is opened and each changed pass is selected. The
cursor lands on its window before the settings pair is previewed. Minimum
and maximum appear together so crossing the previous maximum cannot
display an invalid intermediate range. The normal nonmoving cue modes
omit movement and preserve the same native scope and validation.

One scoped commit changes only each eligible row's native `minTimeMs`,
`maxTimeMs` and fixed end mode. Already-set and disabled rows are
untouched. If any row that needs a change has a linked window, the whole
edit is blocked. The same modifier-window model path also validates the
window portion of the compound velocity search. The standalone command
never modifies that search's other settings. One atomic native Undo restores
the exact original settings. The compact Voice Undo uses the same
real-pass guidance. History records this specific window transaction so
Undo/Redo restore just its time fields without re-creating rows or touching
other controls. Escape, a replaced run, a different tab, changed
setup or an unfinished guide cannot leave a partial edit.

## Dependent navigation

The optional second action moves to the start or end of the **same frozen
window**, not another lookup or arbitrary time. “Then go there” means
the last bound (the window end); “then go to that checkpoint” is allowed
only when that bound is the checkpoint itself, not an offset from it.
The two transcripts must agree on whether to move and which bound. A
corrected, uncertain, incomplete or unsupported second action never
falls back to the first one. A pause between the two actions is fine when
the complete plan is independently heard, with the same per-word confidence
floor across the bounded audio segments.

In guided mode the real cursor must visit every changed pass and the
native timeline before any write or seek. The operation revalidates the
original tab, exact rows, base/setup/search revisions and run occurrence.
It writes the settings once and then sets and verifies the native
playhead. If the run changes after the write, it restores the still-owned
window settings and clearly reports that the jump was cancelled. A newer
conflicting edit is never overwritten or reported as a successful jump.
One Undo restores settings only, not the viewer's new position. If the
windows already match, the explicitly requested jump can run without
creating an edit; no matching enabled passes means neither action runs.

This is not a generic duration editor: arbitrary row names and ordinal
expressions, other tabs, linked ranges, or combining this with a search
launch are not accepted. An unspecified “except the first” does not silently
choose a domain. At most twelve actual window changes are
permitted in one request. Voice still has a bounded English vocabulary.

## Verification

The optional native replay test exercises multiple pickups, the moving
playhead reference pin, same-ID run replacement, tab/setup changes,
no-launch conditions and exact Undo. The real A12 guide fixture is
separate and uses local, 16 kHz mono S16LE synthesized PCM (no microphone):

    QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
      /path/to/forevertas-local-control-tests --pass-windows-voice-test \
      /path/to/game/Packs /path/to/installed/speech-model /path/to/pcm-samples

The voice fixture uses the standalone absolute-start clips and the new
spoken capability and range controls. The free recognizer sometimes hears
“write” as “right”; the ambiguous descriptive recording is intentionally
required to leave the setup unchanged. Typed “write” remains supported.
`scoped.pcm`, `scopedDescriptive.pcm`, `scopedModifier.pcm` and `scopedCancel.pcm` are the scoped controls.
The native `--scoped-window-replay-test PACKS REPLAY` test separately uses a
real loaded map with two synthetic checkpoint events, front-of-range pins,
and mixed passes to verify exact filtering, revalidation, Undo and Redo.
The A12 fixture additionally checks actual
selector/arrow ordering and model/Undo state using normal app Voice
mode, with isolated settings. No CPU-throughput or human speech claim
comes from these synthetic tests.

The dependent navigation tests use the exact same scoped editor and
normal Voice presentation:
- `--window-sequence-replay-test PACKS REPLAY` tests order, exact
  settings-only Undo, idempotent navigation, incomplete guidance,
  cancellation, same-ID run replacement compensation and competing edits.
- `--window-sequence-voice-test PACKS MODEL PCM_DIR` tests the actual
  A12 Qt cursor and events, with `allEnd.pcm`, `scopedStart.pcm`,
  `cancelled.pcm` and `unknownSeek.pcm`. Both positive variants use
  the genuine replay pickup and require no confirmation in auto-run mode.
