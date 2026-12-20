# Read this tab's current search result

Say “what is the current best result?” or “show current best result”
in local Voice command mode. The same read works from the typed
command palette. The usual one-line scene answer distinguishes an
active job, a stopping job, and the last retained result. It explicitly
says “base” when that is still the native winner. No search is started
or stopped just to answer, no result is kept or played, and no palette
opens as a side effect.

The read is scoped by the ordinary local command ticket, tab, TAS,
selected run, setup/base revisions, and native search serial. It
consults only the current job's existing cache with matching session
provenance. A selected History row, another tab, incomplete metadata,
or a newer job is not a fallback. “Last retained” is a cached
observation, not proof of a result file or of the latest possible
unpublished winner. No result or input files are read.

A live-only native source tag distinguishes a baseline from a mutation;
attempt count and progress are not a proxy for this. The reader
withholds iteration-zero results, which might be intermediate scores
while the baseline itself is still being evaluated. Numerical
readouts preserve native direction and units, including lower Finish
time in seconds and higher Speed in km/h. A Script result reports only
the retained row's recorded first objective score when that source is
known, not the differently presented metric or the script text. The
read does not rerank results or claim a multi-objective winner. The
distance target's compound result is not described by this command.
Approximation and older-base context are labeled when part of the row.

## Verification

Ordinary local-control tests include native row construction, ranking
direction and time conversion, baseline provenance, stale and mixed
contexts, no History fallback and no Script text exposure. The optional
offscreen Voice test uses a licensed installed TMUF Packs folder with
its A12 guided fixture, a local voice-enabled build, an installed speech
model directory, and two mono signed 16-bit little-endian 16 kHz PCM
fixtures:

    forevertas-local-control-tests --current-best-voice-test PACKS MODEL PCM_DIR

Supply `best.pcm` (“What is the current best result?”) and
`retracted.pcm` (“Show the current best result. No, cancel.”). In an
isolated test HOME, the harness runs a bounded one-worker optimized
CPU Speed search, checks the actual native live/retained cache and
then checks the ordinary Voice scene response. It requests no
microphone, hardware GPU or live desktop access. This is a semantic
test, not a search throughput measurement.
