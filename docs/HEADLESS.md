# Local headless search

The Linux ForeverTAS binary/AppImage has a local, noninteractive search mode.
It uses the same search engine and settings as the desktop search, without
opening the GUI, starting a daemon, or contacting a network service. This is
separate from the remote worker and the MCP relay.

```sh
mkdir -p a12-out
./ForeverTAS.AppImage --search settings.json --packs /path/to/TmForever/Packs \
  --replay /path/to/A12-Speed.Replay.Gbx --out a12-out --threads 1
```

Example `settings.json` (times in the same milliseconds as
the app's search settings):

```json
{
  "schema": 1,
  "backend": "optimized-cpu",
  "attempts": 24,
  "horizon_ms": 2200,
  "validation_seed": 519033,
  "extract_replay_inputs": true,
  "algorithm": {"id": "basic-brute-force", "settings": {"autoPromoteBest": "false"}},
  "modifiers": [
    {"id": "input-insertion", "settings": {
      "minTimeMs": "1000", "maxTimeMs": "1350", "seed": "23", "steerMode": "absolute",
      "steerMinCount": "1", "steerMaxCount": "1", "steerMinHoldMs": "90", "steerMaxHoldMs": "130"
    }}
  ],
  "target": {"id": "scripted-target", "settings": {
    "minTimeMs": "1590", "maxTimeMs": "1590", "script": "max abs(car.yaw - 1.57079632679)"
  }},
  "condition": "car.speed >= 0"
}
```

Settings objects select the app's algorithm, pass, or target ID and override
its default **string** values. The top-level number fields are JSON numbers.
Optional controls:

- Set `base_inputs` to an input-script string instead of
  `extract_replay_inputs`. With neither, the map loads with
  no base driving inputs. To use a Challenge.Gbx, do not request replay input
  extraction. No saved desktop profile or map-editor annotations are read.
- CPU is the default. Choose `reference`,
  `optimized-cpu` or `multi-threaded-cpu`,
  for which `--threads N` can specify the exact worker count.
  Use one worker and fixed seeds for reproducible comparisons, and turn off
  promotion if each attempt should start from the same base. GPU search runs
  only for explicit `cuda` or `hip` with
  a locally available, matching app compute backend, which `--search` does not
  install: open the ForeverTAS window once on that computer, with an internet
  connection, and it installs the one for its graphics card. The optional
  `gpu_batch_size` (1 to 65536) is separate from CPU threads; without it the search
  chooses the size the card runs fastest, so give one for reproducible comparisons.
  Settings written for approximate search (`"approximate": true`, before 0.5.2)
  still run, on exact physics, with a note on stderr.
- The default budget is 10,000 attempts. Optionally add
  `--time-limit S` to stop at the next search boundary
  after S whole seconds (map startup or a device batch may take longer).
  A stopped search writes its best eligible result if one exists. Ctrl+C or
  SIGTERM cancels instead and does not publish a result.

The program prints the completed JSON path. `result.json`
contains the score, scoring time, winner, attempt counts, and the same
formatted best-input script as the desktop. It is published from a temporary
file in the existing output directory and never overwrites a previous result.
Use a fresh output directory for another search.

Exit codes: **0** result written; **1** I/O or runtime failure;
**2** invalid arguments/settings or an existing result; **3** no eligible
result; **130** interrupted; **143** terminated.

## Offline container runtime

Build this example from a private directory containing only an extracted
Linux AppImage that includes the headless mode. The build obtains Ubuntu
runtime libraries; the running example does not need network access and
does not contain any game assets. The AppImage is distributed separately.

```sh
./ForeverTAS.AppImage --appimage-extract
docker build -t forevertas-search -f /path/to/repo/packaging/release/headless-search.Dockerfile .
mkdir -p a12-out
docker run --rm --network none --read-only --tmpfs /tmp \
  --user "$(id -u):$(id -g)" \
  -v /path/to/TmForever/Packs:/packs:ro \
  -v "$PWD/inputs:/inputs:ro" \
  -v "$PWD/a12-out:/out" \
  forevertas-search --search /inputs/settings.json --packs /packs \
  --replay /inputs/A12-Speed.Replay.Gbx --out /out --threads 1
```

Put the example JSON and your replay under `inputs/`.
The AppImage is extracted rather than mounted through FUSE, so the example
does not require a privileged container. Keep installed Packs and replay
mounts read-only; only the chosen output directory needs write access.

## Use named map geometry in Conditions and Custom

An optional top-level **condition_triggers** array defines a snapshot for only
this request. Its coordinates are world metres on the map selected by --replay;
there is no profile lookup or import. The ordinary Conditions and Custom
parsers resolve the same named objects. For example, put the following keys
in an otherwise complete search configuration:

    "condition_triggers": [
      {"kind":"box","name":"Exit","center":[120,12,80],"size":[8,5,14]},
      {"kind":"shape","name":"Apron","origin":[118,10,75],"plane":"xz",
       "depth":6,"vertices":[[0,0],[12,0],[12,4],[0,9]]},
      {"kind":"pose","name":"Line A","position":[124,11,82]}
    ],
    "condition":"inside(Exit) && inside(Apron)",
    "target":{"id":"scripted-target","settings":{
      "minTimeMs":"1000","maxTimeMs":"2000","script":"min distance(car.position, \"Line A\")"}}

A box uses its center and full size (not half extents), and may have
"angles":[yaw,pitch,roll] in degrees. Each shape corner
is a local [u,v] offset from the origin in plane xy, xz, or yz; the positive
depth extrudes along the remaining axis, as in the desktop trigger editor.
A pose supplies a position, not a volume: use it for distance, not inside.
Use the normal Conditions syntax for names with spaces. Names must be
nonempty (at most 256 UTF-8 bytes), free of control characters, and distinct
under native space- and case-insensitive lookup. Each object accepts only
the keys named here for its kind. Numbers must be finite JSON numbers with
magnitude at most 10,000,000; box dimensions and shape depth must be at
least 0.001. Polygons must be simple, nondegenerate, and have 3–256
corners. Limit: 256 objects and 4,096 corners total per request.

The existing Custom target.settings.triggers string remains supported when
condition_triggers is absent. Providing both is an error (even if either
is empty); no implicit merge or preference is chosen.

## Checking a replay

```sh
./ForeverTAS.AppImage --validate run.Replay.Gbx --packs /path/to/TmForever/Packs
```

prints ForeverValidator's JSON report to standard output. Exit status: 0 valid,
1 invalid, 2 not checked. `status` is `valid` with an empty `caveats` list only
when the game's own validation accepts the replay too. Otherwise `caveats` says
what a valid replay needs, for example
`{"kind":"countdown_length","recorded_ms":2540,"stock_ms":2600}` or
`{"kind":"map_world","world":"tmunlimiter","version":"1.3"}`, and `reason` says
why an invalid one is invalid. ForeverValidator's README lists every kind.
