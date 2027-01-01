# Session tests

ForeverTAS used like a person uses it, on a real desktop, for minutes: real mouse and keyboard input through the
desktop, the screen as the desktop shows it, the app's own session log. Each finding comes with the moves before it
and a screenshot; the same seed plays the same moves again.

- `log_check.py LOG...`: what went wrong in any session log (a user's too): crashes, sessions that did not close,
  lost GPU devices, failures, slow stops, freezes (grouped by where the window was stuck), Qt warnings, floods.
- `session.py`: random moves of a TAS session (open replays in tabs, start, watch and stop searches, keep the best,
  evaluate, panels, cameras, play, scrub, undo, close and reopen the app), each checked: it did what it should, in
  time, and the race view shows the car (in sight, drawn where it is: hiding its layer must change those pixels).
  Every log line written during a move counts against it.
- `close_effects.py`: closes the window during a search and checks, from outside, what must have happened by then
  (everything saved, no process, temporary file or lock left, the log's clean end, the next start). Options as
  `session.py`.
- `window_sizes.py`: the interface scales with the window: resizes, maximizes, restores and restarts the app, and
  checks that a window size always shows the same layout. A screenshot per size.
- `desk.py`: the desktop. Linux: sway, headless, with a session bus and the desktop portal (GTK's file dialog).
  The app is started with `FOREVERTAS_AUTOMATION=1 --enable-mcp`, which adds two hidden MCP tools: `ui_items`
  (what is on screen, where, whether a press there reaches it) and `race_view` (where the shown car should appear).
  They are for finding things and checking; every action goes through the desktop.

Linux needs sway, grim, dbus-daemon, xdg-desktop-portal(-gtk), python3 with numpy, and `desk_input`:

    tests/session/linux/build.sh BIN_DIR
    tests/session/session.py --app PATH/ForeverTAS --packs PACKS --replays A.Replay.Gbx,B.Replay.Gbx \
        --out OUT --minutes 5 --helpers BIN_DIR [--seed N] [--width W --height H --scale S]
