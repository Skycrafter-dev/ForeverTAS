# Toggle Build on best on the selected Basic strategy

In local command mode, say **“Turn on build on best”** or **“Turn off
build on best.”** “Enable build on each new best” and its disable
counterpart are also recognized. The option belongs only to the
selected tab's native **Basic bruteforce** strategy in this action.
A different strategy, missing or malformed setting, active search,
or changed setup is refused, rather than switching anything or
guessing which setting to write.

Standard Voice uses the existing cursor animation. It opens the real
Search panel if needed, reveals the real **Build on each new best**
switch when clipped, and waits for the frame with the cursor at that
specific switch before committing. An arrival alone is not a write:
the native action rechecks the ticket, tab, TAS, setup and base
revisions, strategy, old Boolean, and idle search after the history
gesture starts. The actual setting, not a temporary visual checkbox,
changes once. Independent local recognition must agree on on/off.
Use the explicitly selected reduced-motion preference for the same
native action without animation, or enter an explicit typed command.

A verified edit makes one scoped native Undo/Redo step. It restores
only this Boolean, including a physically absent factory override
when appropriate. It does not reapply devices, passes, target,
Strategy, inputs or other preferences. This action neither starts
nor stops a search nor switches any panel other than the normal
Search view in guided Voice.

## Verification

The regular local-control test suite covers native typed and
reduced-motion edits, an already-set no-op, blocked unknown and other
strategy options, wrong/stale/repeated visible anchors, a synchronous
edit/revert, and one exact native Undo and Redo.

With the offline voice model available, the optional GUI test exercises
the same normal QML action and the existing cursor trace on its real
native Basic settings control:

    forevertas-local-control-tests --build-on-best-voice-test MODEL PCM_DIR

Supply mono signed 16-bit little-endian 16 kHz `enable.pcm` (“Turn on
build on best.”) and `retracted.pcm` (“Turn on build on best. No,
cancel.”). The fixture uses an isolated setup with no search,
microphone, active desktop, hardware GPU or full app recording.
