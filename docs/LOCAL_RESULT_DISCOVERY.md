# Read-only native result references (isolated proof)

The discovery helper was first proven separately on the progressive app
efb4c629. The [current-result voice adapter](LOCAL_CURRENT_RESULT.md)
now uses the current-job scope only. The History selectors below remain
typed discovery helpers; they do not have a voice action, change what
the viewer shows, or read result files.

## What to ask the helper

On the window thread **ReadActiveLocalResults(tabs)** takes the active
tab's native **cached** retained row and history page. It never requests
a different page, starts simulation, reads the saved input script,
opens result folders, changes a view, or selects/promotes/saves a run.
Use **DiscoverLocalResult(snapshot, request)** for an already interpreted
request. Scope is explicit:

| Request | What the native data can say |
|---|---|
| Current job / retained | The controller's authoritative currently retained row. It could still be the original baseline. The live row is not a saved-file proof or a claim that the input improved. |
| Selected history / selected completed | The selected restart's eligible completed cached row, not a row guessed from cursor location or playback. Aborted rows and rows without a declared saved input do not count as completed results. No result file is opened to verify that declaration. |
| Selected history / latest completed | The latest eligible completed native restart number in the selected session. Need the newest page; if the viewed page has no eligible completed row but older ones exist, return incomplete. An explicitly page-local request can name its page limit. |
| Selected history / best **displayed primary** | A narrowly labeled native table primary-column comparison only, not a whole-optimizer, cross-job or multi-objective winner. A whole-session result needs complete cached visibility. Do not silently downgrade that request to current-page ranking. |

A bound reference includes active tab/TAS/map, selected run, setup/base
revisions, search generation, and opaque current/selected session
identities; a row has its source role, native restart and a fingerprint
of relevant observed metadata. Session owners come from the matching
native cached session rather than the tab's present appearance. A
retained last search can otherwise survive a controller switch to a
different TAS (even on the same map). Unproven provenance is unavailable.
Older history without owner metadata can therefore be missing from this
scope rather than be silently assigned a new owner. Hashes do **not**
identify input bytes or authorize any later operation.

Return an explicit stale outcome if the run/TAS/job/selected session or
bound result changed. Ordinary attempt-count updates do not replace the
same metadata identity. Return incomplete for missing history pages and
ambiguous with bounded visible restart choices when comparable proof
or a unique primary best is missing. Report observed metadata, not
candidate validation that never happened. No raw session/file path,
input script or scripted objective text is provided to discovery.

## Native comparator and time provenance

Display speed is converted m/s → km/h, time ms → seconds and finish ns
→ seconds, as in the actual table. Ordering uses native direction
(lower Finish time, higher speed, etc.). When the actual primary
column declares an objective index, rank by **objectiveScores[index]**,
not the raw displayed metric. Known rows must agree on target,
concrete base revision, approximation convention and column contract.
The private objective expression in a column's tooltip affects its
opaque descriptor fingerprint; an identical visible name does not make
two scripted objectives comparable. This is still only the **displayed
primary** score, not a general authorization to compare different target
configurations or pick a Pareto winner. Exact ties remain choices
rather than adopting the UI's presentation tie-break as user intent.

A result Finish-time *metric* is a recorded row field with its native
unit. This helper does not resolve a viewer Finish split as a true
native finish clock or use a completion-frame fallback as a result.
The presence of native approximate comparison metadata is preserved;
this query does not independently replay or certify physics.

## Proof and integration

The CPU-only, no-app probe performs **29 native read-only checks** and
compile-checks the actual active-tab getter adapter. It uses
SearchSessionStore::LiveRow and native target column definitions for
observable row fixtures; saved-role fixtures use the same schema with
controlled completion metadata. It tests direction and hidden sorting
key, unlike scripts/bases/targets, stale replay/TAS/job, exact large
attempt counts, incomplete pages, ties, aborted/no-input/null results,
and no result-role fallback. No real on-disk history or microphone was
used, and this is not a guided/full-app execution test.

    RESULT_TEST_CPU=2 tools/check_local_result_discovery.sh \
      /path/to/efb4c62/app/build /path/to/Qt \
      /path/to/pinned/Validator /path/to/isolated/scratch

An integration adapter should bind the result role first (for example
“best this search” versus “latest saved restart”). Use one small
clarification if both contexts are credible, then reread the same
source on the window thread. A response can say “not yet” without
starting a search, changing selection or opening any files. Viewing,
using as base, rerun and saving remain intentionally separate future
native actions, not side effects of discovery.
