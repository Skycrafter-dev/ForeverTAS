# Typed dependencies and receipts for local Voice plans

The ledger is a pure C++ contract. It does not interpret speech, visit
controls, dispatch Qt actions, start a search, or mutate a timeline.
The normal app now uses it for the scoped seek → play adapter; the other
rows below are tested contracts for incremental adoption, not a claim
that every product route already uses the ledger.

## What it models

| Typed shape | What stays bound | When a dependent step can proceed |
|---|---|---|
| Scoped pass-window edit → seek → optional read-back | Native original window references/type, selected tab and replay, full pre-/post-setup fingerprints | The verified setup revision advances by exactly one and its new fingerprint matches the detached plan. The seek uses the same resolved endpoint. An already-set eligible window needs no write; zero eligible passes is a refusal, not a free seek. |
| Explicit completed History result → open copy → its pickup → optional read-back | Explicit History selection/restart/input fingerprints; an independently identified new native tab and TAS | The native creation receipt confirms the new tab. Then its full settled preview must match the copied input fingerprint. Resolve the event there, never against the previous/current tabs opportunistically. At most six actual pickup occurrences are offered; only one offered ordinal is selectable. |
| Already-resolved replay event → play | The native occurrence (including an explicitly chosen repeated pickup) and original view | First verify the exact paused seek, then independently admit Play on that same still-owned cursor. End-of-run seek cannot become a Play that wraps to the start. Read back the immediate native playback transition at the intended tick. |
| Read-only pair | Two separately bound replay scopes plus each resolved observation tick | Read only after both source pins revalidate. The actual sample times must match the frozen ticks. The existing native comparator still establishes that the samples represent the same intended checkpoint, and reads any precise event time; the ledger does not rank or compare raw telemetry. |

`ResolveReplayEvent`, `RevalidateReplayEvent` and
`BindLocalPassWindowRange` still do the clock work. “That checkpoint” in
a window continues to be the very same occurrence before its offset;
a moving playhead cannot reinterpret “next.” Clock values passed to a
viewer are the seekable tick, not an off-grid recorded finish time.
Ambiguous window endpoints and ambiguous comparisons remain unresolved
until their native adapter supplies an explicit choice. A copied
replay's ambiguity can be resolved without reopening it.

## Scope and commit boundary

- A binding names the command lease, immutable tab/TAS/map identity,
  setup and base revisions, search serial and complete setup
  fingerprint. The selected replay identity additionally includes map
  load and run revisions. For an input preview, add the settled preview
  serial and exact input fingerprint. A recycled run ID, visible
  title or ordinary cursor drift is not evidence that the underlying
  object stayed the same.
- Populate these values in the owning Qt thread from native models.
  A user gesture, modal, running job or competing owner belongs to the
  existing command/claim guard. The `allowed` observation bit records
  that check, not arbitrary speaker permission. For a new tab's pending
  preview, keep the same scope and leave the replay pin empty until
  exact native readiness is proven. Absence of a pin is not a loaded frame.
- Stage display-only cues using the existing cursor code. Just before
  the synchronous native effect, the adapter both checks its painted
  control and calls the typed admission method. Each stage admits
  one effect once. An admission never grants another action, starts
  a timer, runs a callback or survives a stale scope.
- Record native observations after the real action. Matching values
  alone are not proof that this request wrote them. An uncertain native
  acknowledgment cannot waive that distinction or enable rollback.
  Acknowledgment may arrive after cancellation: leave the plan terminal,
  record any real effects, and do not enter the next phase. While the
  native receipt is still pending, avoid saying “nothing changed.”
- A confirmed created copy is kept on cancellation, missing pickup,
  or loss of the active new-tab claim. Cancellation never authorizes
  closing it. The one scoped window inverse is available only after
  failure, while the exact owned post-write revision and fingerprint
  still match, if a seek has **not** been verified. Inverse read-back
  must observe a new revision with the original setup fingerprint.
  It never rewinds the viewer or undoes a later human edit. Keep a
  confirmed seek separate from a later failed read-back. If an effect
  cannot be verified, report that rather than guessing it happened or
  claiming that nothing happened.

## Incremental adoption

1. In the existing pass-window adapter, supply the already-resolved
   pass scope and expected native setup fingerprint once the detached
   validation succeeds. Continue using the existing pass subset,
   linked-window and effect validators and review rules. Replace only
   the hand-wired transition between native write receipt and dependent
   seek with `admitWindowWrite` / `recordWindowWrite` and
   `admitSeek` / `recordSeek`. Using the ledger does not replace
   `EditHistory` or the narrow native inverse.
2. In the existing History adapter, keep actual saved-input/map
   preflight and its explicit selected-row check. Bind the real copy
   receipt from tab creation, then provide the ready observation from
   the existing settled-preview check. The copied tab handoff is an
   explicitly allowed transition; it is not “whatever tab is active.”
3. Independently pilot comparison/read-back on the read path using a
   native sample taken at the requested bound tick, then compare the
   actual observed receipt. Do not let a read produce a write permit.
4. For seek → play, pass the already-bound `ReplayEventResolution` to
   `SeekThenPlay`; don't resolve its bare phrase again. At the real
   timeline cue, admit before pausing, then verify the exact paused
   visit. At the separate Play cue, admit only if the paused playhead
   still equals the bound destination. Record `playing()` and time
   immediately after the synchronous native call, before a playback
   timer advances. The optional inverse is the actual prior
   playhead in milliseconds and prior playback bit, captured at
   timeline admission, not utterance start. It is available only
   while the exact paused seek is still owned and new playback
   neither began nor might have begun. Resuming the old state is
   restoration, not permission to start new playback. If restoring
   cannot be verified, keep the partial seek/Play receipt clear.

This is deliberately not a stack of text commands. There is no
dynamic tool dispatch, general rewrite language, arbitrary automatic
fallback, third mutation, search start, cross-map comparison, or
implicit result keep/save/delete. Composed search startup still has
its own validation and belongs to a separately designed terminal
effect if it ever adopts this contract.

## Proof

The small Qt Core-only `forevertas-local-plan-ledger` test target
uses the measured A12 stock guide pickup (6.380 s) and timeline end
(19.090 s; recorded Finish 19.099 s), plus explicit native-shaped
fixtures for repeated occurrences, foreign tabs and unverified effects.
The proof is 85 checks under C++17 with strict warnings and UBSan.
It tests the native orderings, the pure seek → play handoff, no-op/choice/read-back paths,
and mixed, stale, interrupted and causal-readback refusals. It does
not measure speech, hardware performance, or product integration.
