
# Composed voice search (experimental)

This branch accepts a bounded, structured search plan in English. It does not interpret arbitrary text as QML, shell, a desktop action or a request to another machine. The existing typed command palette and short voice commands remain separate.

> Put the race at the checkpoint time, make the input modifications from 0.5s to the checkpoint pickup time, and brute force for maximum speed, though add Y condition to be at least 82. Start the search on optimized CPU. Notify me with a ping if it gets base plus 2 km/h speed, or after 5,000 iterations.

- **Checkpoint.** A single collected checkpoint on the displayed run makes “the checkpoint” unambiguous. Use “next checkpoint” or a checkpoint number for multiple pickups. The application resolves the time from the actual run; it never hardcodes the guide's checkpoint or invents a time from track geometry.
- **Before release.** Once a complete checkpoint reference and words from the next clause are recognized across multiple audio blocks, the cursor can move the *view*. No configuration, input script, permissions, device choices, or search history are written. Escape and a rejected final plan undo an owned view move; human takeover or a changed run never gets overwritten to restore it.
- **After release.** The full plan must parse, bind to its original tab, run, base and settings revision, validate in a detached copy, and present changes at actual controls. It visits each changed pass’s real selector and time fields. Pending display is not persisted. Startup waits for the full valid plan and happens after the pointer has visibly reached **Start**, without a confirmation dialog in opted-in command mode. A clipped or missing guided target does not permit hidden changes.
- **Meaning.** The modification window applies to existing enabled passes, without changing their kinds, steering settings or input script. The motion path admits at most twelve changed pass windows. Linked windows or active autorestarts are intentionally refused until their ownership is clear. New conditions use the native expression language, the canonical world Y field (metres), and conjunction with existing conditions. The search uses native Basic bruteforce, total speed after the start of the modifications through the existing search end, and only the local CPU with its **Optimized** exact engine. It does not change the horizon or the user's global CPU worker count.
- **Ping and Undo.** One local alert fires when the first verified event is a qualifying speed gain **or** the specified number of completed attempts. The worker measures the original base with exactly the same total-speed/time scoring and existing conditions. The alert uses the first qualifying native report, at or above the attempt threshold; sampled or parallel reports need not arrive on the exact threshold attempt. The newly requested Y eligibility rule applies to candidates. No promoted candidate is substituted for the original base. If the original base cannot be scored, the search does not run. The alert does not stop or restart a search or send a message off the computer. Stop controls the job; one Undo restores the prior setup after it stops.

The parser is not an open-ended agent. It has no cross-tab or cross-project transaction runner. Arbitrary search types, external alerts, arbitrary condition expressions from spoken tokens, restart policies, and undocumented commands are not executed.

## Speech and proof

The recognizer only produces text; the composed plan is parsed from the complete final transcript after release, and only that result may prepare the search. Live text while speaking is display only: the view checkpoint requires a stable prefix with a next-clause boundary. The whole utterance is buffered (up to 2 minutes) and never dropped while the decoder is busy; incomplete audio is never submitted as a successful command. This is push-to-talk, not ambient listening. Independent live microphone and held-out speaker testing remain necessary.

Use [hexgrad's official Kokoro-82M](https://huggingface.co/hexgrad/Kokoro-82M) synthetic speech for the demonstration. The model and [official Python package](https://pypi.org/project/kokoro/0.9.4/) are Apache-2.0. That package supports Python 3.10–3.12. This setup uses an isolated Python 3.12.11 environment, CPU-only PyTorch 2.8.0, Kokoro 0.9.4, Misaki with its English plug-in and pinned spaCy G2P data. The demo passes explicit local model and voice paths with Hub offline flags. No device recording or hosted speech is used. Kokoro generates the demonstration audio; the app's recognizer transcribes it. No large weights or Python environment are tracked or required for the native application.

Pinned author revision f3ff3571791e39611d31c381e3a41a3af07b4987:

| File | Expected SHA-256 |
| --- | --- |
| kokoro-v1_0.pth | 496dba118d1a58f5f3db2efc88dbdc216e0483fc89fe6e47ee1f2c53f18ad1e4 |
| voices/af_heart.pt | 0ab5709b8ffab19bfd849cd11d98f75b60af7733253ad0d67b12382a102cb4ff |

The parser and one-shot alert thresholds have an independent CPU-only test:

    ctest --test-dir ../build -R '^forevertas-local-search-plan$' --output-on-failure
    ../build/forevertas-local-search-plan-tests --benchmark

Parser timing and synthetic audio latency do not measure display scanout, headset latency or every speaker. The recorded demonstration and race fixture are private and separate from the source checkout.

## Measured A12 timing and next latency improvement

On the stock A12 guide, the local cursor reached the real checkpoint 5.434 s into a 21.850 s Kokoro utterance. The run stayed paused at pickup tick 638 (6.380 s) while the remaining speech arrived; there were no persistent setup writes, no started search, and no confirmation. After release the local optimized CPU search launched in 4.298 s, then measured the frozen base at 639.3315 km/h and armed a target of 641.3315 km/h or 5,000 completed attempts. The initial 37.6 s recording ends at 223 real attempts; no alert is depicted as triggered in this recording.

In that take, delivering the end-of-audio signal to Qt took 12 ms. The remainder includes final recognition, detached configuration validation and 18 painted action steps: thirteen for revealing and staging three native pass windows, four for the target/condition, and one for Start. The native commit is sequenced after that last cursor-arrival frame. This is presentation and local processing, not a confirmation wait. The worker's separate baseline measurement starts afterward. These are capture timings on a shared software-rendered test workstation, not real-display latency guarantees.

The next safe optimization is to stage already closed pass-window clauses during the rest of the same utterance, using a distinct pending token and unchanged setup revision. Resolve the real start and pickup end first; only then navigate the dropdowns and display the provisional windows. On the final transcript, reuse the visible work only if every target, range, setup revision and scope matches; discard it on corrections, cancel, configuration change or unsupported tails. Never launch, persist a window, or arm a job from an unfinished transcript. Moving the first thirteen presentation steps earlier is a design estimate, not a measured result.

Native A/B checks used an intentionally unreachable gain with the 5,000-attempt limit, which pinged once at exactly 5,000, and a separate small gain threshold which pinged once on a qualifying real candidate at attempt 31 (639.93 km/h against the 639.33 km/h original base). These checks exercise the two worker paths; they do not claim a +2 km/h gain occurred during the preview. Neither alert stopped its worker. A spoken cancellation exercise did move the early view, then restored it on the final correction, with no persistent changes or search.

With the independent acoustic witness enabled, the native A12 replay still moved the view at 6.043 s in the same 21.850 s utterance, and launched once at 4.233 s after release (4.219 s after release delivery to Qt). A separate paced decoder replay finalized the exact CPU plan 29 ms after release; that measurement does not include UI presentation. The same native UI test replayed a formerly misrecognized “optimized GPU” recording; it rejected the plan, restored the provisional view, and wrote no setup or job. An independent real-audio contrast also rejected “world Y at most” rather than changing the comparison.

## Progressive preview in the production voice path

Opt in to **Run local commands** in the tab-strip microphone menu. The typed
palette, inspection mode, manual controls, and simple commands keep their
existing behavior. Once a later clause establishes the end of the previous
one, the streaming recognizer may offer provisional native presentation:

1. Checkpoint reference: resolve a pickup in the selected replay; move the
   actual playhead after the cursor has arrived.
2. Mutation window: open the real pass dropdown, visibly select each
   affected enabled pass and preview the two time controls. Unchanged or
   disabled passes are not selected, and unsupported/linked windows are
   not silently edited.
3. Goal and condition: reveal the native total-speed target and world-Y
   condition controls only after separately recognized clause boundaries.
4. CPU selection if necessary: show the exact local backend controls; it
   never starts until final release and both speech checks accept the
   complete plan, including the alert rule.

Preview rows and settings belong to an utterance, tab, replay, setup
revision, and search generation. Only the overlay's temporary field
values and owned viewer state change during speech. Revision/anchor loss,
a changed or ambiguous hypothesis, human control, cancellation or opt-out
withdraws the preview without overwriting intervening edits. An actual
face-valid match can keep already painted steps after release; the final
snapshot is independently validated and swapped atomically with a single
native setup Undo. A stale or changed target cannot be written through an
old cursor coordinate. There is no confirmation click for this supported
clear command. Cancellation discards unfinished decoder audio before the
next utterance, not just its Qt messages.

Measured on the stock A12 guide in the private software-rendered verifier,
one positive live run moved the checkpoint at 5.846 s, displayed the three
completed pass windows at 10.488/11.466/12.363 s, goal at 12.834 s and Y at
16.161 s, all before the 22.100 s release. The measured GUI
release→native start was 341 ms versus 4,219 ms in the older guided flow.
These are timings of the app, not an ASR benchmark or a guarantee on
other hardware. The test only feeds prerecorded English Kokoro to the
same production voice path; no fixture-specific command or controls
are used by the app.

The short A12 recording requests **60 completed attempts** so the
genuine local chime is visible, rather than silently accelerating 5,000
attempts or pretending the +2 km/h threshold was met. The worker reports
at observation intervals, so it may first observe ≥60 at 61 or later.
The unshortened 5,000 threshold and the independent speed-ping arm are
tested separately; this watch does not stop the search. Do not treat
software-rendered demo throughput as CPU search performance. All
capabilities remain a defined subset, not arbitrary alphanumeric or
desktop commands. Contextual reference-to-native-action coverage is
tracked in the separate coverage inventory.
