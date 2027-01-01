# ForeverTAS: TAS tool for TrackMania Nations Forever and United Forever

<img src="packaging/icons/dev.skycrafter.forevertas.png" alt="ForeverTAS logo" width="96" align="right">

[![Release](https://img.shields.io/github/v/release/Skycrafter-dev/ForeverTAS?style=flat-square)](https://github.com/Skycrafter-dev/ForeverTAS/releases/latest)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue?style=flat-square)](LICENSE)
[![Discord](https://img.shields.io/badge/discord-ForeverTAS-5865F2?style=flat-square)](https://discord.gg/P6bhcpW6YB)
[![Website](https://img.shields.io/badge/website-forevertas-222?style=flat-square)](https://skycrafter-dev.github.io/ForeverTAS/)

ForeverTAS is a free, open-source TAS (tool-assisted speedrun) tool for
TrackMania Nations Forever (TMNF) and TrackMania United Forever (TMUF), for
Windows and Linux. It doesn't run inside the game: it simulates the races
itself with [ForeverValidator](https://github.com/Skycrafter-dev/ForeverValidator),
the game's physics rebuilt bit for bit. That lets it try huge numbers of
inputs at once on your CPU or on an NVIDIA or AMD graphics card, and every
run it finds drives exactly the same in the game.

![ForeverTAS searching for a faster finish time on A12-Speed, with the In-game view, the input timeline and the search results](docs/images/search.jpg)

## Download

- **Windows:** [ForeverTAS-Windows-Setup.exe](https://github.com/Skycrafter-dev/ForeverTAS/releases/latest/download/ForeverTAS-Windows-Setup.exe)
- **Linux:** [ForeverTAS-Linux.AppImage](https://github.com/Skycrafter-dev/ForeverTAS/releases/latest/download/ForeverTAS-Linux.AppImage)

You also need TrackMania United Forever installed: ForeverTAS reads the maps
and cars from its `Packs` folder. Nations Forever alone isn't enough, since it
only has Stadium. One download works on every computer: at start, ForeverTAS
downloads the module for your NVIDIA or AMD card by itself, and it offers
updates when a new version is out ([installation and updates](docs/UPDATES.md)).
macOS is not supported.

## What it does

- **Searches (bruteforce).** A search changes your inputs after a chosen time,
  simulates the run and keeps the change when the result is better. The
  **target** says what better means: finish time, speed at a moment, entry
  into a box, distance to a point (also measured around walls), a car pose,
  stunt points, or your own formula. **Conditions** filter the runs, for
  example a minimum speed. **Passes** pick how inputs change: random or
  smooth steering, changed, added or deleted inputs.
- **Built-in setups** for the start trick, finish time, speed into a box,
  getting closer to a checkpoint, the uberbug and the nosebug.
- **CPU and GPU.** Searches run on all CPU cores, on NVIDIA cards (CUDA) and
  on AMD cards (HIP), on all seven environments, always with the game's exact physics.
- **Other computers.** Search on a rented GPU, Google Colab or Kaggle, or
  with other players' computers in a group ([remote searching](docs/REMOTE.md)).
- **Race view.** Every run in 3D, drawn close to the game by the In-game view
  (Vulkan 1.2). Play runs tick by tick, compare them with a replay such as a
  world record, rewind, use savestates, or take over and drive yourself with
  the keyboard or a [gamepad](docs/GAMEPAD.md).
- **Tabs and TASes.** Several TASes open at once, each searching in the
  background; the History panel keeps every result found on the map.
- **Sharing.** A run or a search setup fits in one line of text to paste in
  Discord. With **TAS together**, several people work on the same map and see
  each other's runs live.
- **TMInterface inputs.** Input scripts use TMInterface's format, so inputs
  copy between the two tools, and a replay's inputs can be extracted straight
  into ForeverTAS.

![The start of A12-Speed in ForeverTAS's In-game view, with two runs' trajectories](docs/images/in-game-view.jpg)

## Getting started

1. Install ForeverTAS and start it.
2. Choose the `Packs` folder of your TrackMania United Forever install.
3. Open a replay (`.Replay.Gbx`) or a map (`.Challenge.Gbx`) with **File > Open**.
4. Pick a target and passes, or a built-in setup from the Search panel.
5. Press **Start**. New best runs show up in Results as they are found, ready
   to copy as an input script.

The Help panel in the app explains every control. The [guide](docs/GUIDE.md)
is the complete reference.

### Race view keys

| Key | What it does |
| --- | --- |
| Space | play the selected run |
| Arrow keys | take over and drive from the current tick |
| R (hold) | rewind |
| D / F | one tick back / forward while paused |
| Q / E (A / E on AZERTY) | slower / faster: 1/100x to 50x |
| F1-F4, Shift+F1-F4 | load, save a savestate |
| Enter or Backspace | respawn |
| Delete | play the base inputs again from the start |

Keys can be changed in **Edit > Preferences > Controls**.

## Documentation

- [Guide](docs/GUIDE.md): the whole application, setting by setting
- [Conditions and custom targets](docs/CONDITIONS.md)
- [Tabs, TASes and History](docs/TABS.md)
- [Searching on other computers and TAS together](docs/REMOTE.md)
- [Local headless search and container example](docs/HEADLESS.md)
- [GPU backends](docs/GPU_BACKENDS.md) and [GPU safety](docs/GPU_SAFETY.md)
- [Render modes](docs/RENDERER.md)
- [Gamepad driving](docs/GAMEPAD.md)
- [MCP server](docs/MCP.md) for AI assistants (off by default)
- [Installation and updates](docs/UPDATES.md), [packaging](docs/PACKAGING.md)
- [Search components](docs/SEARCH_COMPONENTS.md) for developers

## Build from source

ForeverTAS is a C++ and Qt 6 Quick application. CMake `FetchContent` pins
ForeverValidator to an exact commit (its `GIT_TAG` in `CMakeLists.txt`). The
embedded build disables the ForeverValidator CLI and tests and links its
native asset adapter and core simulation library.

The pinned preset gives a reproducible build from the exact public
ForeverValidator commit:

```sh
cmake --preset pinned
cmake --build --preset pinned
ctest --preset pinned
```

For day-to-day development, create `CMakeUserPresets.json` from
`CMakeUserPresets.json.example` once and set
`FETCHCONTENT_SOURCE_DIR_FOREVERVALIDATOR` to your local ForeverValidator
checkout. This file is ignored because its path is machine-specific. The local
preset has its own build tree and always uses the current ForeverValidator
worktree, including uncommitted changes:

```sh
cmake --preset local-validator
cmake --build --preset local-validator
ctest --preset local-validator
./build/local/bin/ForeverTAS
```

The committed dependency hash only changes when ForeverTAS deliberately
adopts a tested ForeverValidator revision. Use the pinned preset as the final
check before pushing.

### The In-game render mode

The In-game render mode is a library beside the app (`src/render_module`)
that draws with [ForeverViewer](https://github.com/Skycrafter-dev/ForeverViewer)'s
renderer. The build fetches ForeverViewer at the commit pinned in
`cmake/RenderModule.cmake`, builds what the module needs of it, and installs
the module beside the app with the licenses of what it includes; releases
ship the module of the same commit. The first build also downloads and builds
the module's video encoders (OpenH264, SVT-AV1, minimp4) and a Bink-only
FFmpeg. The test `forevertas-render-module-loads` checks that the app finds
and loads it.

It builds with GCC or Clang and needs Vulkan headers, libjpeg, OpenSSL, zlib,
GLM, EGL, Python 3, nasm, bison, flex, make and curl; on Windows, MSYS2's
MinGW-w64 toolchain (found in `C:/msys64`, or set `FOREVERTAS_MSYS2_ROOT`;
configuring tells which packages it needs).
`-DFOREVERTAS_BUILD_RENDER_MODULE=OFF` builds the app without it (no In-game
mode). `FETCHCONTENT_SOURCE_DIR_FOREVERVIEWER` builds it against a local
ForeverViewer checkout instead of the pin.

## Community

Questions, bug reports and TAS talk: the
[ForeverTAS Discord server](https://discord.gg/P6bhcpW6YB). There is also a
[ForeverTAS page on trackmania.wiki](https://www.trackmania.wiki/wiki/ForeverTAS).

## License

MIT, see [LICENSE](LICENSE).
