# Inspect the selected search strategy

Say “show the active strategy settings” or “show the selected strategy
settings” in local Voice command mode. The same read is available as
“show strategy settings” in the typed command palette. The short answer
on the scene might be **Basic bruteforce · Build on best off**. The full
answer lists the selected strategy's registered settings, not the
evaluation target, pass settings, or search history.

The settings come from the selected tab's actual configuration, not a
copy of factory defaults. If a search is running, the answer is
explicitly about the **selected setup**. It does not infer a running
job's original settings from mutable controls. The answer does not
change any control, move the cursor, open a palette by itself, start a
search, read outside the app, or save anything. Other command modes and
the recognizer's confidence and retraction rules are unchanged.

The read is synchronous on the owning Qt thread and scoped to the current
command ticket and selected tab, TAS, run, base and setup revisions, and
search serial. An edit/revert or tab replacement during speech is treated
as a changed context rather than reinterpreting the read against another
tab. Unknown or invalid setting encodings are withheld. Only native
booleans, integer settings and the known native tree-search choices are
displayed. The values describe what is configured, not which options a
particular device uses or whether the setup can launch.

## Verification

The regular `forevertas-local-control` CTest includes native Basic
bruteforce and Tree search settings, selected-tab isolation, edit/revert
staleness, privacy filtering, and unchanged setup, base, and search
serials. For an optional voice-enabled build, exercise the existing
ordinary Qt Voice frontend with offline mono signed 16-bit
little-endian PCM (16 kHz), not a microphone:

    QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
      /path/to/forevertas-local-control-tests --strategy-voice-test \
      /path/to/installed/speech-model /path/to/pcm-samples

The sample directory has `strategy.pcm` (“Show the active strategy
settings.”), `selected.pcm` (“Show the selected strategy settings.”),
`possessive.pcm` (“Show the active strategy's settings.”), and
`retracted.pcm` (“Show the active strategy settings. No, cancel.”).
Supply your own samples. The test feeds them at the original rate and
checks the compact scene answer, no act before release, no exposed
configuration on retraction or uncertain recognition, no cursor or
review UI, and unchanged native app configuration. A synthetic voice
test does not measure microphone or spontaneous speech accuracy.
