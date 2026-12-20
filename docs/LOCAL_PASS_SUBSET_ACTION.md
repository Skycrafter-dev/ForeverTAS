# Disable Brake-writing passes, leaving the first match as-is

Reference command: **Disable brake-writing passes except the first matching
one.** The active setup's real modifier access metadata supplies "writes
Brake", including configured but currently disabled rows. The order is the
native Passes list filtered by that capability. The command keeps the first
match's current state and disables the rest. It never enables the first
match. Same-named passes, unrelated Gas or steering rows, linked windows,
remembered options, and any already-disabled rows remain distinct and
unchanged.

The typed palette applies this reversible edit after Enter as it does other
pass edits. In cursor-guided voice mode the existing pass dropdown opens
for each row that will change, selects it, and previews the checkbox before
saving anything. The unchanged and excluded rows get no fake visits. The
staged receipt binds the active tab/TAS/map/run, setup and base revisions,
search serial, selector and exact original rows. At completion it is
revalidated against the live native state and checked again after beginning
the actual history gesture. A single native batch changes the flags, and
existing **Undo last pass edit** restores the original setup in one step.
Escape, current-owner changes, manual setup changes, lost UI targets, and
incomplete visits cannot partially apply the batch.

"Except the first" without a known domain asks whether the user meant the
first matching Brake writer or the first row in Passes and does not keep a
write ticket. Restate with an explicit order. The setup-row wording is not
interpreted as a chooser position: if the first setup row isn't a Brake
writer, the exclusion is rejected, not dropped. "First enabled", other
channels, extra instructions, and arbitrary ordinal/range speech are not
implemented by this narrow action. The general planner in
[LOCAL_PASS_SUBSET.md](LOCAL_PASS_SUBSET.md) has wider typed building blocks,
not broader app-level commands.

No new GUI path, network, microphone, or other action registry is used. It
does not change other pass verbs, replay navigation, playback, timing,
evaluation physics or the user's Minimum Time changes.

## Reproducible scope

Normal native build: the planner and thin pass clause interpreter are part
of the ForeverTAS GUI library. The test binary accepts
`--pass-subset-action` to run the test scoped to this feature. It also runs
native pass regression checks in the normal test suite.

Standalone from the clean pinned efb4c6295b4a59b2138272552c990d1e46bd31fd
app checkout and matching release build:

    tools/build_local_pass_subset_action_probe.py PINNED_APP_BUILD NEW_SCRATCH_OUTPUT

This rebuilds only pass-specific replacement objects and the existing app
test into scratch. It links the original compiled app models and resources;
no existing checkout, executable, QML, or model is rebuilt or modified.
Run under a software-rendered test display with an isolated home/settings,
as for the existing guided UI fixture. No physical input device is needed.
The optional `--pass-subset-audio MODEL GENERATED_PCM_DIR` fixture uses
recorded/synthesized 16 kHz mono S16LE files, the real local decoder, and
the real native transaction (but not the graphical guide in that same
test). It doesn't access the microphone. This checks distinct final
transcript behavior and application, not general speech accuracy or
real-time latency.

This probe uses fixtures named `matched`, `ambiguous`, `negated`, `enabled`,
and `corrected` (extension `.pcm`). The five spoken texts were:

1. Disable brake writing passes except the first matching one.
2. Disable brake writing passes except the first one.
3. Do not disable brake writing passes except the first matching one.
4. Disable brake writing passes except the first enabled one.
5. Disable brake writing passes except the first matching one. No, wait.

The first prepared the exact native subset; the second clarified; the rest
produced proposals with no write-capable plan. These were local Kokoro
af_heart synthetic inputs, with no microphone. The separately tested actual graphical route staged
row 4 and row 5 (real dropdown and checkbox) before one final write.
