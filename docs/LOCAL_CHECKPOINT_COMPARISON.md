# Compare the first pickup on two already-loaded runs

In opt-in local Voice or the typed palette, ask **“How far ahead was
the selected History run at the first checkpoint compared with the loaded
Comparison car?”** You can also say **“Compare the selected History run with
the Comparison car at the first checkpoint.”** Select a completed result in
History and load the desired Comparison car yourself before asking.

This read-only action compares the **settled preview of one explicitly
selected completed local History result** with an **explicitly named
existing Comparison car**. It does not infer a comparison against Base,
current best, newest History, another tab, or a stale car. It cannot open an
archive, load a comparison replay or run a simulation on request.

Both times are observed canonical viewer race ticks, not the script input
clock, search's "At" column, playhead, a geometry crossing estimate, or the
time recorded by the original historical search. The reply names the loaded
History preview and Comparison car. Signed delta is `reference - result`:
positive means the result is ahead, negative behind, zero tied. Millisecond
labels show the actual 10 ms-sampled clock and make no sub-tick claim.

## Binding

- The caller supplies the actual explicit History selection key and version
  (the app already keeps `voiceResultKey` and `voiceResultRevision` for
  History copy) and names `LoadedComparisonCar` as the reference. An empty
  or ambiguous selection/reference produces a clarification with no data.
- The already-selected native local completed row, loaded inputs, archive
  score provenance, canonical map key, and exact settled `preview` frame
  generation must agree. Old Base frames have the same ID and are not
  acceptable. Input, role, replacement and failed or partial builds cannot
  stand in. Approximate, foreign, unfinished, mixed, injected active seed,
  or otherwise unverified sources are refused. The History clock is still a
  re-play of those inputs, not a reconstruction claim about the original
  archive's runtime.
- The physically independent Comparison run is an existing native replay
  loaded by the UI. Its own load serial and native collision/rules key must
  agree. A newer failed/mismatched reference load is not silently replaced
  with the prior car by this query. Scope, row fingerprint, explicit choice
  version and both frame generations are rechecked when a bound reference is
  reused. Inspecting does not navigate, change run choice, edit or start.
- This slice only supports a single ordinary physical checkpoint slot and
  single lap. The viewer carries collection counts, not a slot/lap identity
  on every pickup. It must not compare first-looking pickups on different
  gates or give ambiguous lap timing. Counters must rise to exactly one on
  adjacent 10 ms samples from the zero clock, not a Finish marker, skipped or
  reset samples, or a synthesized split for a count jump. If no stopwatch
  evidence appears in the first 120 s, nothing is returned.

`InspectLocalCheckpointComparison` and `localPlayedCheckpointPair` are the
typed seam. Local control captures the explicit row and two already settled
native preview/reference generations at the beginning of a request. It reads
the actual pickup clocks only after interpreting the complete read-only
command. It never substitutes a reference that loaded or changed in the
meantime. If the question omits the reference when both runs are ready, reply
**“the Comparison car.”** That follow-up uses the same held context and
expires; it is not permission to load or choose a car. Standard Voice answers
in the compact on-scene status, without a confirmation, cursor action, or
typed editor.

## Proof

Run `forevertas-local-checkpoint-comparison-tests --clock-only` for synthetic
clock/placeholder checks without game files, or pass the game's stock A12
Guide Packs path to exercise the exact real History/Comparison workflow on
an isolated test profile. The test builds one completed local result on the
authorized stock replay from its own 120 ms delayed donor inputs, actually
settles those inputs in the viewer, and separately uses the installed A12
replay as the existing Comparison car. It verifies the native pickups (6.500
s vs 6.380 s, -120 ms), stale refresh and role reuse, no-op inspection and
refusals. No microphone, GPU, external services or original project data
changes are needed.

The optional local probe reuse script links just the three changed native
objects and the native test to already-built pinned 89aea5e native models:
`tools/build_local_checkpoint_comparison_probe.py COMPILE_DB_BUILD HISTORY_COPY_BUILD SCRATCH`.
Run it on a single allowed CPU with the original build paths read-only. The
test binary is written only into scratch.
