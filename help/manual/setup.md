# Getting started

## The game {#packs}

ForeverTAS works with TrackMania Nations Forever or TrackMania United Forever, installed on your computer: it reads the maps' blocks and the cars from the game's **Packs** folder. It looks for that folder by itself (Program Files, Steam, and Wine prefixes on Linux). If it doesn't find it, use **File > Set packs folder**: the `Packs` folder inside the game's install, for example `C:\Program Files (x86)\TmNationsForever\Packs`. Pick the game's own: a copy of the Packs folder somewhere else (in Downloads, say) has no `GameData` folder beside it, and In-game and Simplified need that one (the race view then says so and draws the map as Neutral does).

## Open a run {#open}

**File > Open map or replay** (Ctrl+O) opens a replay (`.Replay.Gbx`) or a map (`.Challenge.Gbx`). It asks where the run goes: a new TAS, or the base of a TAS you already have. A replay brings its inputs; a map starts with none.

You can also paste a run code (Ctrl+V) or drop a replay, a map or a code on the window. A new tab (Ctrl+T) starts empty: open a map or replay in it, or paste a run code.

## The window {#panels}

- **Race view**: the map and every run on it. **Playback** plays them.
- **Inputs**: the selected run's inputs, tick by tick.
- **Base**, **Target**, **Passes** and **Search**: what a search starts from, what it aims for, what it may change and how it runs.
- **Results** and **History**: the search going on, and every search made on the map.
- **Help**: what the control under the pointer does. **Ctrl+M** opens this manual where it says more.

Panels can be moved, tabbed together or hidden: see [Panels](panels).

## A first search {#first}

1. Open a replay of the map you want to improve.
2. Play it (Space) and pick one part to improve, for example the start.
3. **Target**: what is better there, for example the Speed at 2.10 s.
4. **Passes**: their time window covers the seconds just before that moment.
5. **Results**: press **Start**, let it run, then **Stop**.
6. When the best is better than the base, **Keep** makes it the new base.

**Setups** (Search panel, or the Edit menu) fill in steps 3 and 4 for common jobs, and keep your own.

## Guided first run {#guide}

**Help > Guided first run** walks you through two searches on A12-Speed, a map that comes with the game, starting from the game's own demo run of it.

## Updates {#updates}

When ForeverTAS starts, it looks for a newer version and offers it: **Install** downloads it and restarts into it. **Help > Check for updates** looks again whenever you like. A copy that can't update itself (not installed by the installer, or an AppImage in a folder you can't write to) offers its download page instead.
