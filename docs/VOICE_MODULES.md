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

A version that fails is remembered and not tried again; the previous version,
then the module that comes with ForeverTAS, takes over.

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

A trap, a fuel stop, a result outside memory or over its limit, or a bad shape
is a fault: no action from that module, and its instance is discarded and
rebuilt from the file before its next request.

`VoiceModuleChain` holds the modules in order of preference (selected,
previous, bundled). A request goes to the first module; on a fault, or when the
app's validator rejects the answer, the same request goes to the next one.
A module with 3 faults is skipped for the rest of the session.

`kind` may also be `bind` (`intents`: 1-16 command intents in the
`local_voice_codec/1` encoding): the module needs to know whether those intents
bind to the current run. The app binds each one, adds `{"intent", "bound"}`
(`bound` null when it does not bind) to the request's `bindings` and asks again
with the same request, in the same turn (at most 4 rounds; a fifth `bind` is no
answer). Binding reads the live state only, so the rounds see one state.

## How the app asks (`src/app/voice_understanding.*`)

At start, and whenever the selected module changes, the modules the store
chose (selected, previous, bundled) are loaded on a background thread and every
request goes through them (a request that arrives first waits for them). When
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
