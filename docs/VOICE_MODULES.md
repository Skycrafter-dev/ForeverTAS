# Voice modules

Voice control understands what you say with a **voice module**: a small
WebAssembly program from [ForeverTAS-Voice](https://github.com/Skycrafter-dev/ForeverTAS-Voice).
Modules get better between ForeverTAS releases: the app checks for new ones
and installs them by itself. The app never lets a module do anything itself:
a module only answers with the steps it understood, and the app checks every
step before running it.

## What a module can ask for: the action surface

`ForeverTAS --export-capabilities FILE` writes the action surface as JSON
(`forevertas.capabilities/1`); MCP clients get the same document from the
`list_capabilities` tool. It lists:

- **member** capabilities, `<object>.<member>`: every public `Q_INVOKABLE`
  method and writable `Q_PROPERTY` of the app's controllers
  (`src/app/action_surface.cpp`, `kObjects`), read from their Qt
  meta-objects, with argument names and types (enumerations with their
  values). A new controller method is in the surface as soon as it exists.
  Each member has a **safety class** and an **undo** behaviour, set by hand in
  `src/app/action_surface_reviewed.inc`:
  - `read`: answers, changes nothing; `view`: changes only what is shown;
  - `undoable`: one undo step; `review`: the app asks before running it;
    `create`: makes something new (a tab, a TAS, a file).
  - A member nobody has classified yet is `review`, with no undo.
- **action** capabilities, `voice.<id>`: the voice actions of the in-app
  voice control (`src/app/local_intent.cpp`).
- **setup** capabilities: the steps of a spoken setup program (box target,
  its place and size, the input window, a condition).
- `context`: the values a module receives with each request (tabs, setups,
  triggers, the viewer's time, and every readable property of the objects).
- `excluded`: what is not reachable, each with its reason: on-screen items,
  the window's pointer and keyboard handling, internal bookkeeping, file and
  folder choices (only you pick files), structured or object arguments,
  sharing your work or computer with other people, live driving input, and
  installs that need your click. `tools/action_surface_audit.py` (a test)
  fails when a class with operations is neither in the surface nor excluded.

## What the app checks

Before anything runs (`src/app/voice_answer_check.cpp`):

- every step names a capability of the surface, with arguments of the right
  names, types and ranges, and refers only to items the context lists;
- a request makes at most one change besides its setup steps;
- an answer to an older state of the app changes nothing;
- review and create steps show the app's confirmation first.

### Standalone setting steps

The following settings are available only when the host advertises the
corresponding typed capability. A reflective member of the same name is not
a voice action. Each step must be given on its own; it never starts a search
or replaces a pass, and only the entry step chooses another target.

| Typed capability | Live grounding |
| --- | --- |
| setup.velocity_hold_v1 | Velocity selected. `kind` is `speed`: how many ticks in a row the speed must hold, 1–16. |
| setup.steering_hold_v1 | A numbered input-insertion pass; whole 10 ms ticks fitting its editing window. Update either bound or both at once. |
| setup.trigger_weight_v1 | Selects the built-in target Entry time + speed and sets its speed weight (`speed_percent`, 0–100: 0 is the earliest entry, 100 the fastest), as one undo step. Needs a box or a shape on the map: the one the Box or shape target has, or the one already set when Entry time + speed is the target. |
| setup.anti_trigger_v1 | An existing, unambiguous numbered box and a whole-tick interval inside the search horizon. Adds one anti-trigger, listed in the Conditions panel. |
| setup.pose_secondary_v1 | Pose selected; speed or time. |
| setup.last_improvement_condition_v1 | One comparison of the same current and last-improvement fields; native condition compiler validates it. |
| setup.checkpoint_collision_distance_v1 | One condition on the distance between the car's collision shape and a checkpoint of the map: `relation` (lt, lte, gt, gte) and `millimetres`. Optional `checkpoint` is the checkpoint's number in the race view, from 0; without it, the nearest one. |
| setup.race_goal_v1 | Selects the Stunt points target. |
| setup.search_controls_panel_v1 | Shows or hides the Search controls panel. |
| setup.trajectory_tail_v1 | A 0–120 s trail (0 means the whole trajectory). |
| setup.comparison_offset_v1 | The same, settled comparison replay in the current tab. Sets its display offset, not its recorded inputs. |
| setup.comparison_shift_v1 | Adds signed whole milliseconds to the captured display offset (positive is later). Refuses stale replay/offset or a resulting offset outside the range; does not clamp. |
| setup.comparison_inputs_v1 | One `source_id` ref from the live `comparison_input_sources_v1` list. Simulates that exact source as the comparison car on this tab/map; no Base edit or search. |

Comparison source rows have `id`, `kind` and `name`: current Base (`base`), a selected retained History result (`history`), a known same-map saved TAS (`tas`), or a draft the user explicitly staged via **Compare with inputs… → Keep for voice** (`pasted`). An unavailable, ambiguous or stale source is not a request for another ghost. Never pass script bytes, clipboard text or a file name as `source_id`. The app rechecks the native source before adopting its simulation; a failed replacement leaves the current comparison and Undo stack intact. Undo restores the previous comparison and its offset without rerunning the source. This step must stand alone.


The host rechecks the tab and the particular setting at the point of use,
after any guided cursor visits. A changed setting adds one scoped Undo/Redo
step; it never restores unrelated search fields or changes a replacement
comparison replay. Manual graphics changes still stay out of edit history.

## Versions and updates

The list of module versions, `voice-index.json`, is published with
ForeverTAS-Voice's releases next to its signature `voice-index.json.sig`
(Ed25519, base64). The app accepts the list only when the signature matches
the key built into it (`FOREVERTAS_VOICE_INDEX_KEY`) and its `serial` is not
older than the last list it accepted; it keeps that list for starts without a
connection.

A version is used only when:

1. its file's SHA-256 is the one the signed list gives;
2. it is compatible: its interface, `min_app` and the capabilities it
   `requires` are this app's (otherwise the picker shows it greyed with
   "Needs ForeverTAS x or later");
3. the voice host loads it and its built-in self-test passes.

A version that fails is not tried again on its own; the previous version, then
the module that comes with ForeverTAS, takes over. Choosing a version or
**Check for updates** tries it again. A downloaded file is hashed again before
it is loaded: a file changed on disk is not used.

**Edit > Preferences > Voice** lists the versions with their changes:
**Latest compatible** (the default) follows new versions; choosing a version
keeps it (to go back to an earlier one). Modules live in the app data folder
(`voice-modules/`, one folder per version; the one in use, the previous one
and a kept one stay).

## voice-index.json

```json
{"schema": "forevertas.voice-index/1", "serial": 7,
 "modules": [{"version": "0.5.1", "interface": 1, "min_app": "0.5.0",
              "requires": ["search.start_search"], "optional": [],
              "sha256": "...", "size": 412345,
              "url": "https://github.com/Skycrafter-dev/ForeverTAS-Voice/releases/download/voice-modules/forevertas-voice-0.5.1.wasm",
              "changelog": "Understands ranges like \"from 2 to 3 seconds\".",
              "selftest": {"cases": 312}, "built_from": "<commit>"}]}
```

`packaging/voice/voice-sign.py` makes the key pair (`keygen`), checks a list
(`check-index`) and signs it (`sign`); the private key stays on the signing
computer. The public key it prints is committed as
`packaging/voice/voice-index.pub`, which every build reads; a build without
that file uses only its bundled module.

## The host

Voice understanding (transcript -> program, clarify question or refusal) runs as
a WebAssembly module. The module interface (version 1) is specified with the
module's source; this page describes what the app does with a module
(`src/app/voice_wasm_host.*`).

### Interpreter

WAMR 2.4.6, fast interpreter only (`third_party/wamr`, `cmake/Wamr.cmake`):
no AOT, JIT, WASI, libc, threads or SIMD; bounds checks in software (no guard
pages, no signal or exception handlers); built with `-ffp-contract=off`, the
same configuration on Linux and Windows.

A module imports nothing. It sees only what the app writes into its memory (the
capabilities document, then one request at a time) and returns JSON.

### Limits

| | limit |
|---|---|
| module file | 16 MiB |
| linear memory | declared maximum <= 512 pages (32 MiB) |
| fuel, `fv_understand` (with the input buffer) | 60 M instructions |
| fuel, `_initialize` + `fv_init` | 400 M |
| fuel, `fv_info` / `fv_selftest` list | 2 M / 20 M |
| request / capabilities | 256 KiB / 1 MiB |
| response / `fv_init` / `fv_info` / `fv_selftest` | 64 KiB / 8 KiB / 8 KiB / 4 MiB |

Fuel counts interpreter instructions, so a module stops at the same point on
every CPU and OS (the test pins the count of one request). 60 M is about 50 ms
on a current desktop core. `ForeverTAS --check-voice-module` loads a module
exactly as the app does; with `FV_CHECK_FUEL_SCALE=N` it multiplies the budgets
(measurements only).

### Loading (`VoiceModule::load`)

In order, the first failure is the reason shown:
1. Binary: WebAssembly 1.0, no imports, no start function, one memory with a
   maximum, exported as `memory`; every interface export with its exact
   signature (`_initialize` optional).
2. `fv_interface()` == 1; `fv_info` has a version, interface 1, and every
   `requires` capability exists in this app.
3. `_initialize` (if exported) and `fv_init` with the app's capabilities
   document return `{"ok":true}`.
4. Self-test: every case of `fv_selftest` runs through `fv_understand`; the
   response must have a valid shape, match `expect` (`say`, `repaired`,
   `debug`, `id`, `module` ignored) and pass the app's validator. Cases that
   use a capability this app lacks are skipped unless marked `must`; at least
   90% must run. The first case runs again at the end and must answer the same
   bytes (no state carried between requests).

Signature and hash checks of downloaded modules come before this (the signed
index and the store, `src/app/voice_modules.*`).

### Answers

A response must be a UTF-8 JSON object with `interface` 1, the request's `id`
and `context_revision`, and a `kind` of `program` (1-16 steps of
`{capability, args}`), `clarify` (`question_id`, `question`, 0-8 options with
a label and steps), `refuse` (`reason`) or `none`.

A trap, a result outside memory or over its limit, or a bad shape is a fault: no
action from that module, and its instance is discarded and rebuilt from the file
before its next request. A request that runs out of fuel, or is answered with a
well-formed program of more than 16 steps, gets no action either but is no
fault: it was too much for one request, and the module stays in use.

`VoiceModuleChain` holds the modules in order of preference (selected,
previous, bundled). A request goes to the first module; when that gives no answer, or the
app's validator rejects the answer, the same request goes to the next one.
A module with 3 faults is skipped for the rest of the session. A request larger
than the host accepts is refused without asking a module and is no fault. When no
module answers and the request was too much for one, the user is told: "That
request was too complex." (fuel) or "That was too much at once." (steps), with
"Please say it in shorter steps. Nothing changed."

`kind` may also be `bind` (`intents`: 1-16 command intents in the
`local_voice_codec/1` encoding): the module needs to know whether those intents
bind to the current run. The app binds each one, adds `{"intent", "bound"}`
(`bound` null when it does not bind) to the request's `bindings` and asks again
with the same request, in the same turn (at most 4 rounds; a fifth `bind` is no
answer). Binding reads the live state only, so the rounds see one state.

## How the app asks (`src/app/voice_understanding.*`)

At start, and whenever the selected module changes, the modules the store
chose (selected, previous, bundled) are loaded on a background thread and every
request goes through them (at start, a request that arrives first waits for
them; later, the modules in use go on answering until the new ones are loaded).
A command of more than 750 characters (`kMaxVoiceText`), typed or heard, is refused
before any module sees it, so it is never a module's fault. When
no module passes its checks, or none loads, voice control is off: requests get
no answer and the app says why ("the voice module that comes with ForeverTAS
failed its checks; reinstall ForeverTAS or pick another voice version"). The
app's own copy of the decision code (`src/app/local_voice_decision.*`, the code
the preview module is built from) answers only in tests and golden recording.

Requests (interface 1, `mode`):

| request | sent by | answer |
|---|---|---|
| `typed` | the command field | program / clarify / refuse (`status_hint` blocked or invalid) |
| `speech` | a spoken final (`confidence`, `native_final`, `stable`, `preview_staged`) with the engine's N-best (`alternatives`, `[0]` = the final), after `bind` rounds | the whole decision: program (run; `uncertain`: a one-option card when it binds), clarify with options (`status_hint` choices: the card of readings), refuse (`status_hint` disagree / invalid / blocked), none (`status_hint` proposal: the text goes in the box); `text` when a reading other than the final was chosen |
| `speech`, `final` false | a live partial | none with `prefix` (the provisional search-plan view) |
| `readings` | the engine's N-best for one final when nothing may run ("check before submitting"; `alternatives`, `permit_navigation`, `rank_only`) | agreement, disagreement, a seek every reading names, or a card of the readings (`status_hint` agree / disagree / unsupported / blocked / navigate / choices), after `bind` rounds |
| any, with `pending` | words answering a card (`options`, `allow_default`) | the chosen option (`choice`), cancelled or unrelated |

Every final request's `context` carries `pending_choice`: true while a replay or
comparison choice the app offered is still open (16 s, same run and setup); a
module refuses a bare "the first one" without it.

Command arguments are the `local_voice_codec/1` objects
(`src/app/local_voice_codec.*`): lossless, so the app runs exactly the command
the module meant, through the same functions as before (review, guided passes,
confirmations and the one undo step are unchanged).

`forevertas-voice-decision-golden` records requests and the app's own answers
for a text set in six input modes; with `--module FILE` it requires a module to
give the same answer to every request (the bundled module's gate:
`forevertas-voice-module-golden`).


### Voice search setup operations (post-0.5.2 host)
Only use an operation after the host advertises its exact version.

- The request's local GPU setter context lists devices already ready for search on this computer,
  the selected device if it is in that list, and whether the active setup is editable. An empty
  list or two devices with no single selection is not evidence for a generic “use the GPU”.
- The GPU + Basic operation takes exactly one ready backend ID. It sets Basic bruteforce and the
  selected local backend together, without starting a search. The existing remote-device setting
  is not changed by this local backend selection.
- The Basic + Start operation consists of its setup step followed by the one ordinary Start
  command. The prospective strategy is checked using the current target, conditions, inputs and
  local devices. A rejected launch does not leave Basic selected or add an Undo step. The user's
  search-consequence review preference still applies.
- The configure-only finish-distance operation takes an exact positive race tick and whether
  Basic was explicitly requested. It sets Distance to finish at that tick, using the loaded map's
  finish lap. Setup-only never launches, including when a module offers it together with Start.
- A spoken reply to the active card can carry that reply's own recognizer alternatives. The reply
  is tied to the card and the tab state. Plausible alternatives (within 3 log score units) that name
  different choices, or cancel versus select, do not choose anything. A recognizer that returns
  only a native final still works. Mouse selection is unchanged.
