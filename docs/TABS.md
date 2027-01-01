# Tabs, TASes and maps

ForeverTAS keeps several TASes open at once, each in a tab, on the same map
or on different ones, and searches in several of them at the same time.

- A **map** is a track, known by everything the race reads from it
  (`mapKey`, `viewer::MapKey`: a hash of the collision triangles and their
  surfaces, the checkpoint and finish triggers, the car's shapes and the race
  rules: environments, car, play mode, laps, stunts time limit). Inputs run
  the same on two maps with the same key; a lap race variant of a track is
  another map. It owns the results history: every search on it, whatever its
  TAS.
- A **TAS** is a named strategy on a map: its run (the base inputs), every
  change of them (its lineage: the replay it came from, the results kept, the
  edits, the TAS it was branched from, a run code), and a default setup.
- A **tab** is a window onto one TAS with a setup of its own (passes, target,
  conditions, search, autorestart). It starts from its TAS's default
  setup; **Save setup to TAS** (right-click a tab) makes its setup the TAS's
  default. Two tabs on the same TAS share its base.

## Tabs

The tab bar is under the menu bar. A click shows a tab; a double click
renames it (an empty name goes back to the TAS's name); the middle button
closes it; drag a tab to move it; the right button has Rename, Duplicate,
Save setup to TAS and Close. A tab is named after its TAS; a second tab on
the same TAS (Duplicate, Open in a new tab) is "Wall line (2)", and a
duplicate of a renamed tab "its name (2)", so no two tabs have one name. **+** (Ctrl+T) opens a new tab, with no map yet
and the shown tab's setup. Ctrl+W closes the shown tab (a tab that is
searching asks first: its search stops). Ctrl+Tab and Ctrl+Shift+Tab (or
Ctrl+PgDown and Ctrl+PgUp) go to the next and previous tab.

A tab that is searching shows a green dot and its attempts so far. Resting
the pointer on a tab shows its card: its name, TAS and map, a picture of its
run seen from above (its base inputs' run in white, its search's latest best
in green), its search's state, best, attempts and attempts per second. The
TASes panel shows every tab's live best and attempts side by side.

The cards' pictures show the runs over the map seen from above: its blocks
(a 32 m grid), its checkpoints (yellow) and finish (red), where the runs
start (a white dot) and end (a ring); their corner says which line is
which, and when the two are one run.

Graphics > Runs > **Show other tabs on this map as ghosts** shows, in the tab
shown, the other tabs on the same map as cars of their own, each named over
its car (runs "Tab: name"): each one's search's latest best, else its best,
else its base inputs' run.
A tab closed takes its car away.

When ForeverTAS starts again, every tab reopens as it was (its TAS, its
setup, its name, its camera, the tab shown), its search stopped.

A results folder has one window: starting ForeverTAS again while one is open
on it shows that window (`src/app/window_instance.h`). With another results
folder, a second window opens. When the results folder is not there at the
start (its drive is not connected), ForeverTAS says so; the tabs found in it
once it is back are kept in `tabs.json` after the window's own, and open at
the next start.

## Opening a replay or a map

File > Open map or replay reads the file's map and inputs, then asks:

- which **TAS**: a new one (from the replay's inputs, or from the start of the
  map for a challenge), or one of the map's TASes, whose base becomes the
  replay's inputs (for a challenge: that TAS as it is);
- which **tab**: a new one or this one (this one only when it is not
  searching).

A tab with no map takes what is opened without asking about the tab, and a
map with no TAS yet needs no question at all.

A new TAS is named after what it starts from: a replay by its file's name,
a run code by its map and finish time ("A01 0:23.45"; its map alone when it
does not finish), the start of the map by the map, a History row by its
TAS, search and restart ("Wall line, search 1, restart 2"), a branch by its
TAS and time ("Wall line from 2.60"). A name the map already has gets a
number ("A01 2"). The window asking which TAS says the new one's name.

## Keeping a result

**Keep** makes inputs the TAS's base: in Results (beside Copy all) the
current best, in History the row chosen; so does Keep in Attempts, Copy
current race, an edit of the base input script and the MCP tool
`use_best_as_base`. Each is a revision of the base, in the TAS's lineage with
the tab that made it and where the inputs came from. An edit right after an
edit from the same tab, before any search started from it, replaces it.

### Two tabs on one TAS

A kept result is the base of every tab on the TAS at once. A search that is
running in another tab goes on from the base it started its restart with:

- with autorestart on, its next restart searches from the TAS's base as it
  is then (a restart is a fresh start from the base, its results are judged
  against it, and History records which base revision each restart searched
  from);
- with autorestart off, it keeps its base until it ends; the Search panel
  says that the base changed, and the next search starts from the new one.

A running restart is never switched to another base halfway: its target may
not be the other tab's, so the new base is not always better for it, and a
restart's results would no longer compare with each other.

## Searching in several tabs at once

Each tab has its own search; a tab in the background keeps searching. This
computer is shared equally between the searches running:

- **CPU threads.** Worker threads (Search > Worker threads) is how many
  threads every CPU search shares. With N threads and k tabs searching on
  the CPU, each runs about N / k (the odd threads go round, so over time each
  gets the same); a search with fewer threads (Optimized CPU has one) leaves
  the rest to the others. A tab alone uses them all. Which of a search's
  threads run goes round too: each thread runs its own attempts (and its
  part of an autorestart's attempts), so each gets the same time, and the
  same seed and settings give the same result however the threads are
  shared.
- **Each graphics card.** Searches on the same card take turns, a batch at a
  time (a search's base run and its measurements are batches too); the one
  that has had the least time on the card goes next, so each gets the same
  time whatever its batch size.
- Room and group machines (docs/REMOTE.md) search for one tab at a time: the
  tab shown when a search starts uses them until it stops.

Each tab's attempts are shown on its tab, its card, its Results panel and
the TASes panel (each tab on a TAS with its live best, attempts and
attempts per second), so tabs searching side by side can be compared.

## What a tab keeps in the background

A tab keeps its search (running), its viewer (its map's scene, its runs, its
time, its driven attempts) and its camera. Switching to a tab only shows
them: nothing is loaded again. The window's state that is the same for every
tab stays: panels, graphics, the glass look.

- The map of each tab is loaded once, in the background, as the tabs reopen.
- The race view draws the shown tab only; the graphics card holds the shown
  tab's map.
- A tab's own memory is its map's scene and its viewer's simulation (for
  driving and previews), and while it searches its search's world (on the
  CPU, or on the graphics card).
- Undo covers the edits made in the tab shown, since it was shown.

## What follows the shown tab

| Feature | Follows |
| --- | --- |
| Search panels, Results | the shown tab (each tab has its own) |
| History, TASes | the shown tab's map (every TAS on it; History shows the shown tab's TAS first) |
| Race view, In-game view, camera, playback, live race, attempts | the shown tab |
| Simulation debugger (Code) | the shown tab; it stops when another tab is shown |
| Export to MP4 | the shown tab when the export starts |
| Comparison car | the tab that loaded it |
| Whiteboards | the shown tab's map (whiteboards belong to maps) |
| MCP tools | the shown tab, or the tab a tool names (`tab`, see docs/MCP.md) |
| Room and group machines | the tab shown when a search starts, until it stops |
| TAS together: what the others see | every TAS on the session's map (in a tab or not); its best from its tabs' searches, its settings code from the shown tab if it shows it, else another tab on it |
| TAS together: where you are | the shown tab, when it is on the session's map |
| TAS together: the others' cars | the shown tab, when it is on the session's map |
| Graphics styles, telemetry, gamepad, preferences | every tab |

## What is kept where

| What | Kind | Saved in |
| --- | --- | --- |
| Packs folder, worker threads, GPU batch sizes and calibration, sound, look, panels, results folder, file names, ghosts option | app | the app's settings |
| Graphics styles, scripted telemetry, gamepad, whiteboards | app (whiteboards by map) | the app's settings |
| Results history | map | `<results folder>/<map>/<session>/` |
| Base inputs and lineage, default setup, name, map file, origin | TAS | `<results folder>/<map>/tases/<id>/tas.json`, `base-NNNNNN.txt` |
| Passes (with each type's settings), target and the box, shape or pose it uses, conditions, search and its settings, devices and the CPU's physics engine, randomize seeds, search end, preview extent, window chains, autorestart | tab | `<results folder>/tabs.json` |
| The map's boxes, shapes and car poses (its triggers), shared by its tabs | map | app settings, `triggers/<map key>/` |
| Tab name, order, the tab shown, camera | tab | `<results folder>/tabs.json` |
| A running search, its results, the History row chosen, base evaluation | tab | not saved (History is) |

Another results folder keeps the tabs and TASes in use: they are saved in the
new folder too, each TAS with every base revision of its lineage.

Each search's History session says which TAS and tab it ran for
(`tasId`, `tasName`, `tabId`, `tabName` in `session.json`) and its number
(`searchId`: searches are counted over every tab and every run of
ForeverTAS, as the log's "search N" lines), and each restart which base
revision it searched from (`baseRevision`).

Each base revision of a TAS has its file (`base-NNNNNN.txt`) as soon as it
is made, so every revision its lineage names can be shown again.

## The History and TASes panels

Both are dock panels (View > History, View > TASes), docked, floating or
tabbed like the others; by default History is a tab beside Results, TASes a
tab beside Graphics, and TAS together a tab beside Base, Target,
Passes, Search and Code. A group with more tabs than room shows the shown
tab's name whole and cuts the others' short.

### History

History is the shown tab's map's, and has two pages: the map's searches,
and the restarts of the search opened.

**The searches.** Every search on the map, whatever its TAS or tab, saved
or still running. It shows this TAS's (the shown tab's) first, in a TAS
together session too; **All TASes** shows every TAS's searches (the
others' in the session among them), and a TAS chosen in the TASes panel
(History) shows that one's. With nothing to show for this TAS, it says how
many searches the map's other TASes have (someone else's too) and **Show
all TASes** shows them. One row per search:

| Column | What it says |
| --- | --- |
| (mark) | the TAS's colour (bright on each TAS's best search), a green dot while it runs |
| Search | the TAS's searches counted from the first |
| When | when it started |
| Owner | whose it is (TAS together), as soon as one search is someone else's |
| TAS | the TAS it searched for (its name now; "(deleted)"), with All TASes or several TASes |
| Target | what it searched |
| Best | its restarts' best result (running: the live one too); the header says which when every search has the same, else each value has its unit |
| Restarts, Gains | its restarts, and how many beat the base they searched from |
| Tab, Search with | the tab it ran in (a closed tab greyed); the search, passes, device |

Narrow, the least needed columns go first (Search with, Tab, Target,
Restarts, Gains, When, TAS); the number, the best and the owner stay. A
click on a header sorts by it, again the other way; Best sorts best first
within each result kind; running searches stay on top. **Filter** keeps the
searches with every word typed (TAS, tab, target, search, passes, owner);
the number in it is the searches shown (of the TAS chosen). A click opens a
search; Up, Down, Page Up, Page Down, Home and End choose one and Enter
opens it. The right button also has Show only its TAS, Open its TAS in a
new tab, Show its tab, Open its folder.

**A search's restarts.** **← Searches** (Backspace, Alt+Left) goes back;
beside it, which search it is (its number, its TAS when it isn't this
tab's, its owner when someone else's, its target, when it started,
"running"). One row per restart, saved or running:

| Column | What it says |
| --- | --- |
| (mark) | the TAS's colour (bright on the TAS's best), a green dot while the restart runs, a check when it was kept |
| Result | the target's first result (all its decimals); the header says which |
| Gain | the change from the base inputs' own result in the same restart, green when better, red when worse, 0 when the search found nothing better, a dash when the base had none |
| At | the race time of the result |
| Restart | the restart in the search |
| Base | the TAS's base revision it searched from (greyed when the base has moved on) |
| Attempts, Elapsed, When | its attempts, its time, when it was saved |

Narrow, Elapsed, Attempts, Base, At, When and Restart go, in that order. A
click on a header sorts by it; Result sorts best first, running restarts
stay on top. **Gains only** keeps the restarts better than their base.

A click on a row shows its run in the race view (**Show base** goes back to
the base); under the table it says, for the row chosen, its result and
gain, TAS, tab, search, restart, base revision, when, whether it was kept
(and as which revision of which TAS), the target's other result columns
(At, Distance...), what searched (target, search, passes, device, attempts
and time). **Keep** makes it the base of the shown
tab's TAS, **New TAS** starts a TAS from it in a new tab that opens in the
background (History and the tab shown stay; **Show it** shows it), **Copy**
copies its inputs, **Inputs** shows them. The right button also has New TAS in
this tab, Copy exact attempt count, Open its TAS in a new tab, Show its
tab, Open its folder. Keys: Up, Down, Page Up, Page Down, Home and End
choose a row (and show it), Ctrl+Enter keeps it, Ctrl+C copies its inputs.

Resting the pointer on a row shows its card (like a tab's): its result and
gain, whose it is, its run seen from above over the shown tab's base as it
is now, where it came from, what searched, attempts and time, and whether
it was kept. History reads the search's newest 256 restarts at first;
**Show all** under the table reads every one.

**After an interruption.** When a search has a valid best, ForeverTAS
checkpoints its latest saved result and input script in the background. If
ForeverTAS closes unexpectedly, open History again to recover that restart.
It is marked **Recovered after interruption**; the search itself will not
resume. A checkpoint does not replace a restart that was already saved,
and attempts after the last checkpoint are not recovered.

**What is read, and when.** Nothing until the History or TASes panel is
shown, and then off the window's thread: the map's sessions (its folder's, and its 0.3 key's; nothing of
other maps), and for each its `session.json` and `summary.json`, what
History counted of its restarts (`upTo`, the highest restart counted;
`restarts`, `gains`, the result column, `best` and `bestRestart`,
`last`). Restarts saved after `upTo` are read and counted, and the summary
saved again: History keeps it, a search never writes it. A search's
restarts are read when it is opened.

Each restart saves the base inputs' own result in it (`base` in
`restart-N.json`: what the gain is from) and when it was saved
(`savedUtc`); each session what searched in words (`searchName`,
`targetName`, `passes`, `backend`).

Each session also keeps what it started with, so a row can take a search
up again: `setup` in `session.json` is the tab's setup as one of your
setups is kept (`code`, a settings code; `autorestart`; before 0.5.2 also `physics`,
read only to say that approximate search is gone), and
`bases/base-NNNNNN.txt` each base revision its restarts searched from.
A row's **Setup it searched with** lays that restart's pass seeds
(`modifierSeeds`) on the code's turned-on passes: it can be used in a tab,
saved as a setup or copied as a code. **Base it searched from** reads the
session's copy, else (sessions from before) the TAS's own revision file;
it can be shown in the race view, copied, or made the base (a `keep` in
the lineage with `source.base`).

### TASes

The shown tab's map's TASes, oldest first, each with its colour (the same
as in History), its best (of its searches for the target it searched last;
green while a search of it runs), its base revision, its restarts in
History and, a line each, the tabs showing it: a green dot when it
searches, its search's live best, its attempts and attempts per second
(two tabs on one TAS searching with other settings, side by side). A double
click shows it: its tab when one shows it, else in this tab (a new one when
this one searches).

- **New TAS**: from the start of the map, named, in a new tab or this one.
- **Branch**: the TAS chosen with its inputs up to the race view's time, or
  all of them, named, in a new tab or this one.
- **Open**: in this tab or a new one, or show its tab.
- **History**: its rows in History.
- **Rename** (F2).
- **Delete** (Del): asks first (its tabs close; its History rows stay with
  the map); refused, with the reason, while one of its tabs searches.

The TAS chosen shows when and how it was made and its lineage, newest
first: every change of its base (where it came from: a replay, a kept
search's restart, an edit, a branch, a History row) with its tab and time;
a click shows that revision in the race view. Its card shows its run seen
from above over the shown tab's base, its revision, tabs and best.

## For the panels: the C++ and QML API

The window has `tabs` (`app::TabManager`, a list model with roles `session`,
`tabId`, `name`, `tasName`, `mapName`), and the singleton `Preferences`
(`app::AppPreferences`, import ForeverTAS.Viewer).

**Tabs.** `tabs.current` / `tabs.currentIndex` (the shown tab; settable),
`count`, `searchingCount`, `tabAt(i)`, `indexOf(tabId)`, `newTab()`,
`duplicateTab(i)`, `closeTab(i)`, `moveTab(from, to)`, `renameTab(i, name)`,
`nextTab()`, `previousTab()`, `saveSetupToTas(i)`, `sameMapTabs()`.

**A tab** (`app::TabSession`): `id`, `name`, `customName`, `copyNumber` (2 for
"Wall line (2)"; saved as `copy`), `controller` (its
`SearchController`), `viewer` (its `RaceViewerController`), `tas`,
`viewState`, `active`, `setupDiffersFromTas`. Its live state is its
controller's: `running`, `stopping`, `statusText`, `attemptCount`,
`attemptsPerSecond`, `iterationCountText`, `throughputText`, `liveRow` (the
best as a History row), `searchBaseRevision`, `searchBaseBehind`.
`viewer.runOutline(points)` gives its runs seen from above.

**A TAS** (`app::Tas`): `id`, `name` (settable), `mapKey`, `mapName`,
`scenarioPath`, `baseScript`, `baseRevision`, `lineage` (`[{revision, kind,
utc, tabId, tabName, source, note}]`), `origin`, `createdUtc`, `stored`,
`validationSeed`; signals `baseChanged(revision, tabId)`, `nameChanged()`.
A tab keeps a result with `controller.keepInputs(script, source)`.

**TASes of a map.** `tabs.tasList(mapKey)` gives a list model
(`app::TasListModel`: roles `id`, `name`, `tas`, `baseRevision`,
`createdUtc`, `origin`, `lineageCount`; `at(row)`), kept up to date.
`tabs.findTas(id)`, `tabs.openTas(id, newTab)`, `tabs.renameTas(id, name)`,
`tabs.freeTasName(mapKey, name)` (the name a new TAS gets),
`tabs.deleteTas(id)` (closes its tabs; refused while one searches),
`tabs.tabsOfTas(id)`, `tabs.tasBaseAt(id, revision)`.

**New TASes.** `tabs.newTasFromStart(tasId, name, newTab)` (the same map, no
inputs), `tabs.branchTas(tasId, atMs, name, newTab)` (the inputs up to a race
time; all of them when `atMs < 0`), `tabs.newTasFromHistory(session, restart,
name, newTab, show)` (a History row's inputs; with `show` false a new tab
opens in the background). Each returns the new TAS's id and shows it.

**History.** `tabs.historySessions(mapKey, tasId)` (a map's sessions with
their TAS and tab; `tasId` "" for all) and `tabs.historyRows(session)` (its
restarts, with `baseRevision`, `base` and `savedUtc`).

**History** (`app::HistoryModel`, `tabs.history`, one per window): the
shown tab's map's searches and the restarts of the one opened.
`historyShown` and `tasesShown` (the panels set them while they show):
nothing is read while both are false; `loading` while the searches are
read. `searches` (an `app::HistorySearchesModel`): the searches shown,
filtered by `tasFilter` (a TAS id, "" every TAS) and `textFilter`, ordered
by its `sortKey` ("when", "search", "best", "restarts", "gains", "target",
"tas", "owner") and `sortAscending`; `get(row)`, `indexOfKey(key)`,
`sharedResult`. Its roles: `key`, `owner`, `local`, `session`, `tasId`,
`tasName`, `tasKnown`, `tasColor`, `tabId`, `tabName`, `tabOpen`,
`searchNumber`, `targetId`, `target`, `settings`, `passes`, `created`,
`last`, `running`, `restarts`, `gains`, `resultLabel`, `resultKind`,
`better`, `best`, `bestText`, `bestRestart`, `bestCell`, `bestCellUnit`,
`tasBest`.

`search` (a search's key, "" none) opens a search: the model's rows are
its restarts (`readingRows` while they are read), `openedSearch` its roles
as `searches` has them. The rows' filter: `improvedOnly`; order: `sortKey`
("result", "gain", "raceAt", "restart", "base", "attempts", "elapsed",
"when") and `sortAscending` (for "result", false is best first);
`allRestarts`. Read-only: `mapKey`, `count`, `totalCount` (the search's
restarts), `searchCount`, `tasSearchCount`, `othersCount`, `truncated`,
`ownerShown`, `severalTases`, `sharedResult` ({label, kind} when every row
shown has the same first result column). `get(row)`, `indexOfKey(key)`,
`indexOf(session, restart)`, `inputsOf(row)`, `bestOfTas(tasId)`,
`rowsOfTas(tasId)`, `searchOf(session)`, `openFolder(searchKey)`,
`reload()`.

History's restart table puts **When** first by default and lists active
restarts first, then the newest recordings. **At** is the in-race time at
which the result was measured, not when it was recorded. Clicking a header
remembers a separate sort and direction for the search list and for restarts;
dragging or hiding a column does not change the sort. Existing custom
column orders and visibility are preserved.

Roles: `key`, `owner` ("" for this ForeverTAS), `ownerId` and `rowId`
(the source's ids for the owner and the row), `local`, `tasId`,
`tasName`, `tasKnown`, `tasColor`, `tasRevision` (the TAS's base revision
now), `tabId`, `tabName`, `tabOpen`, `session`, `searchNumber`, `restart`,
`running`, `aborted`, `baseRevision`, `targetId`, `target`, `settings`,
`passes`, `resultLabel`, `resultKind`, `better`, `result`, `resultText`,
`change` (result less the base's, in the result's unit), `changeText`,
`gain` (the change, positive when better), `attempts`, `attemptsText`,
`attemptsExactText`, `elapsedMs`, `at` (ms since the epoch), `source`,
`kept` ([{tasId, tasName, revision, kind, utc}]: the TASes' lineage entries
made from it), `best` (its TAS's best for its result), `record` (the saved
restart).

**Rows of other sources** (TAS together): from C++,
`tabs.history()->addSource(model, roles, mapKey)` adds the rows of any list
model whose role names are the roles above; `roles` maps ours to its own
names where they differ, and with a `mapKey` its rows show only on that map.
A row with no owner is "Someone"'s; rows with no `tasId` are grouped by owner
and `tasName`, and into searches by owner, TAS and `searchNumber`. Only a result (`result` or `resultText`) is needed; such rows
have no inputs (no run view, Keep or Copy). Its rows are read again whenever
it changes and go with `removeSource(model)` or when it is deleted. The Owner
column shows as soon as one search is someone else's.

In TAS together, the session's History rows are a source on the session's
map (`{owner: "personName", ownerId: "person", resultText: "result",
changeText: "gain"}`); New TAS on one of them asks its owner for its inputs
and branches it (`branchHistory(ownerId, rowId)`).

**A row chosen.** `controller.selectHistoryRow(session, restart)` makes a
saved row the History row chosen (`selectedInputsText`, what Keep and the
MCP tools read). `viewer.outlineInputs(key, script, points)` works out any
inputs' run on the tab's map seen from above, off the window's thread;
`inputsOutlined(key, points)` follows (the cards' run view).
`tabs.tabsOfTas(id)` also says whether each tab searches (`searching`).

**Opening.** `tabs.prepareOpen(path)` then `openReady(plan)` /
`openFailed(path, reason)`; `tabs.openPrepared(plan, "new" | tasId, newTab)`
(into the shown tab or a new one); from C++, `openPreparedIn(tabIndex, plan,
"new" | tasId)` into another tab, which stays in the background.
A plan's `tases` are the map's TASes, `[{id, name, sameStart}]`
(`tabs.tasChoices`): inputs only become the base of a TAS that starts from
the same validation seed (`sameStart`); `openPrepared` refuses the others.
A plan may also carry `validationSeed` (a new TAS's), `kind` and `source`
(its lineage entry's: a run code's is kind `"code"`, source `{runCode:
path}`). From C++, `TabManager::planRun({scenarioPath, inputScript,
validationSeed, name}, &error)` gives a plan for a file already written.
`refused(reason)` says when a tab cannot do what was asked.

**Run codes and settings codes.** `tabs.shareCodes` (`app::ShareCodes`)
copies and pastes them (README.md, "Run codes and settings codes"):

- Copying a run code replays its run, off the UI thread:
  `copyRunCodeOfTas(tasId)` (the TAS's base), `copyRunCodeOfHistory(session,
  restart)` (a History row's inputs, on its session's map and seed),
  `copyRunCodeOfBest(tabIndex)` (a tab's search's best) each return a request
  number (-1 and `copyFailed(reason)` when there is nothing to copy), then
  put the code on the clipboard and say `copied({what, characters,
  overLimit, message})`, or `copyFailed(reason)`. `making` counts the codes
  being made. `runCodeOfTas`, `runCodeOfHistory` and `runCodeOfBest` make the
  code without copying it: `runCodeReady(request, text, error)`.
- `copySettingsCodeOfTab(tabIndex)` and `settingsCodeOfTab(tabIndex)` (the
  text) at once; a settings code names the tab's map (`mapKey`, `mapName`).
- `ShareCodes.kChatMessageLimit` (2,000): `overLimit` is over it.
- Pasting: `pasteClipboard()`, `readText(text, source)`, `readFile(url)` (a
  dropped file; a replay or map gives `openRequested(path)` instead) read a
  code without changing anything, off the window's thread (`reading`; a new
  read or `cancelPaste()` drops one in progress): `pasted(pending)` or
  `pasteRefused(reason)` (at once for text over 4 MiB). The codec's limits
  (`share_code.cpp`) bound what a code decodes to: counts, a name's and a
  text's bytes, a megabyte of strings in all. `pending` is what was read (`kind` "run" or
  "settings", what it holds, `source`, `characters`); a run code's
  `pending.check` goes from `state` "checking" (`progress` 0..1; first "large"
  for a map of over `share::kLargeShareMapBlocks` blocks, until `checkRun()`)
  to "ready"
  (with `mapKey`, `mapName`, `knownMap`, `tases: [{id, name, sameStart}]`,
  `activeTabEmpty`, `activeTabSearching`, `activeMapKey`) or "failed"
  (`message`). `cancelPaste()` drops it and stops its check.
- Confirming: `openRun("new" | tasId, newTab)` (a TAS only when `sameStart`:
  it starts from the code's seed) writes the map and opens it, returning the
  tab's index; `settingsDifferences(tabIndex)` lists `[{part, from, to}]`
  and `applySettings(tabIndex, saveToTas)` applies it. `used(message)`
  follows either.
- `builtInSetups()` (`[{id, name, description, code}]`) and
  `useBuiltInSetup(id)` (read like a paste).

A TAS's `validationSeed` (a map rebuilt from a run code) reaches its tab's
searches (`SearchRequest::validationSeed`, room and group machines too), its
viewer (`RaceViewerController::setValidationSeed`, set by the tab before it
loads the map), the simulation debugger and MCP sandboxes, and each search's
`session.json` (`validationSeed`).

## TAS together

A TAS together session (docs/REMOTE.md) is on one map. Every TAS of this
window on that map is shared, read from the tabs and TASes as they are: its
name; its best (the latest best of a search in one of its tabs with a
result, a searching tab first; else its base inputs, with no result); the
attempts and speed of its tabs' searches; a settings code of a tab's setup
(the shown tab's if it shows that TAS); the History rows of its tabs'
searches as they are saved. Someone's TAS branched (their best, or a History
row of theirs) is opened like a run code: `openPrepared` with a plan on the
session's map file, a new TAS or the new base of one of yours, with their
seed; its lineage says "branch", its source `{together (the session's name),
person, tasName, result}` or, from a History row, `{together, person,
tasName, row}`.

**The API.** The window has `together` (`app::TogetherLink`): `session`
(`app::remote::TogetherSession`), `mapKey` (the session's map, as TASes have
it, once it is here), `mapReady`, `busy` and `problem` (what it does and what
failed, in words), `sharedCount`; `start(name, group)`, `join(invite)`,
`leave()`, `closeForEveryone()`, `openMap()`, `branchBest(person, tas)`,
`branchHistory(person, rowId)`, `copySettings(person, tas)`,
`settingsLines(code)`, `runOutline(person, tas, points)`, `setPosition(tas,
timeMs, camera)`, `positionOf(person)`; signals `openPlan(plan)` (to show as
`OpenRunDialog` does; `plan.runLabel` names what opens) and
`refused(reason)`.

`session.status` (0 not in one, 1 connecting, 2 connected, 3 connection lost
and connecting again, 4 ended: `session.message` says why), `invite`, `name`,
`mapName`, `host`, `you`, and three list models (`count`, `get(row)`):

- `session.people`: `id`, `name`, `isYou`, `isHost`, `away`, `tases` (how
  many), `lendingToThem`, `lendingToYou`, `positionTas`, `positionTasName`,
  `positionTime`, `camera`.
- `session.tases` (the others' TASes, a person's together): `person`,
  `personName`, `id`, `name`, `result` (as shown; "" for base inputs),
  `hasRun`, `settingsCode`, `searching`, `attempts`, `attemptsPerSecond`,
  `attemptsAt` (attempts now: `attempts + attemptsPerSecond * (now -
  attemptsAt) / 1000` while searching), `bestAt`.
- `session.history` (the others' History rows, newest first, 500 kept a
  person, a newcomer gets each person's last 100): `person` and `personName`
  (the row's owner), `rowId` (to branch it: `branchHistory(person, rowId)`),
  `tas` and `tasName`, `result` and `gain` (as shown: the row's first
  column, and its difference with that TAS's row before), `source` (the tab
  and restart, as shown), `at` (ms since the epoch), `baseRevision` (the
  base revision its restart searched from, -1 unknown).

The History panel shows these rows beside this window's own, on the
session's map (see "Rows of other sources"); a row of yours shared with the
others is the History row `rowId` names (`<session folder name>:<restart>`).
