# Typed registry commands

The local command registry (`src/app/local_intent.cpp`, `kCommands`)
now covers reads and edits across the race view, inputs, passes,
strategy, target, devices, restarts, History, tabs, TASes, setups,
panels and display preferences. `docs/LOCAL_CONTROL_COVERAGE.md` lists
every command with its policy and example; `catalog.json` in the
semantic catalog describes each one's payload and guards.

The phrase grammar is deliberately small: one or a few test phrasings
per command. Free phrasing is left to a later language model that runs
only on requests the grammar refuses.

## Rules every command follows

- **Typed arguments, live resolution.** Names (strategy, target, pass
  type, setup, run, option field) resolve against the tab's own live
  lists, by label or id, ignoring spaces and a label's parenthetical
  note ("basic brute force" reaches "Basic bruteforce"). None or
  several matches is refused, never guessed. Numbers (pass, TAS and
  History row numbers, times, values) are checked against the live
  state at review and again at approval.
- **Reads answer, edits are reviewed.** Every persistent edit stops at
  a review (Apply or Ctrl+Enter). On approval the command recomputes
  its edit and compares the preview and value with what was reviewed;
  any difference (a moved playhead, another selected row, a changed
  count) makes the approval stale and nothing changes.
- **One Undo.** Edits of the setup, base inputs or EditHistory
  preferences run inside one EditHistory gesture, so the app's Undo
  restores exactly that edit. "Undo that" / "redo that"
  (`app.undo_voice_edit`, `app.redo_voice_edit`) act on the last such
  edit only, and only while nothing else has changed the edit history
  since; they are never a generic Ctrl+Z. Restart limits, the
  improvement sound, setups saved, tab/TAS management and clipboard
  copies have no app Undo step (the edit history does not hold them).
- **Inputs are edited by whole lines.** Deleting or shifting refuses a
  held range that crosses the time; changing a value only rewrites the
  single steer/gas line at that time, keeping its own time text, and
  reads the result back through the script parser.
- **Option values are typed by the field.** `search.set_option` takes
  on/off or a number (ms/s for time fields) by the field's registered
  kind; mode and text fields stay in the app. A value that makes the
  setup invalid is taken back at once with its reason.
- **Window actions report back.** Actions only the window can carry
  out (camera focus, panels, layout, the cue setting, History row
  selection, video export, file and folder dialogs) go through the
  `uiAction` signal; the window runs the same code as its own control
  and calls `reportUiAction`, so the reply says whether it happened
  ("Video export isn't available in this build"). Without a window the
  reply is "accepted".
- **Speech.** Names resolved against live lists, option values, pass
  moves, input shifts, TAS numbers and new names are shown in the
  review, so they need no second (free) decoder, whose vocabulary
  garbles them. Numeric quantities the free decoder hears reliably (pass
  on/off/remove numbers, cut times, worker counts, restart periods,
  camera) still need its agreement; its observed spellings of those are
  repaired for the same number only. The recognizer writes "CPU" as
  the letters "c p u", normalized to cpu; "debugger" and "bruteforce"
  are not in its vocabulary.

## Verification

- `forevertas-local-control-registry` (`--registry-test`): every command
  on a real replay fixture: reads against the native state, each edit
  stopping at review, applying, and restoring with one Undo; refusals.
- `--registry-voice-test`, `-2` … `-10` and `--voice-journey-test[-2]`:
  generated speech (FFmpeg/Flite) through the real local recognizer
  into the real window on the stock A12 guide, edits approved with
  Ctrl+Enter. Each case is under 60 s.
- Rerun every speech proof after a parser or phrase change.
