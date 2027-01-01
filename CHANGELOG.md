# Changelog

## 0.5.2

### Searches on graphics cards

- **Exact physics on graphics cards is many times faster**, with the same
  results as on the processor. In a plain search on a Stadium map an RTX 5060
  makes about 430,000 attempts a second. Every target, condition and pass gains.
  A search with a simple condition is about as fast as one without.
- **Exact physics on the processor is much faster too:** a CPU search makes 6 to
  16 times as many attempts a second as in 0.5.1 in our tests, depending on the
  search.
- **Approximate search is gone:** every search now runs on the game's exact
  physics, on the processor and on graphics cards, so what a search finds is
  what the game does. Tabs, setups and searches saved for approximate search
  open as before and search on exact physics; ForeverTAS says so once. Results
  found with it stay in History: they were always checked on exact physics.
- **Gates on every device:** the Gates target now searches on NVIDIA and AMD
  graphics cards, too.
- **Longer custom targets and conditions on graphics cards:** up to 2,048
  operations instead of 256, as many lines as you like instead of 16, and up to
  32 different `car.prev` values instead of 8.
- **Searches start sooner:** a search uses the map that the race view has open
  instead of loading it again, large maps load faster, and a map with scripts
  opens at once when you come back to it.
- **Graphics cards start fast:** Calibrate is on at first, so a card tries
  larger batches in its first search and keeps the fastest size. Before, a new
  install searched 256 attempts at once, far below what a card can do. A number
  you set yourself stays in use.
- **Little free memory on a graphics card:** a search takes the largest batch
  that fits, waits while another program holds the memory, and goes on with
  larger batches once it is free. Stop ends the wait. An 8 GB card with 1 GB
  free searches steadily, in smaller batches and so more slowly. With too little
  free a search says so at its start; how little that is depends on the map and
  the search (on a Stadium map 0.7 GB was still enough, maps with stunts or
  scripts need more).
- **The screen stays responsive:** a search on a graphics card gives the card
  back every few hundredths of a second, also when it runs a whole race. Before,
  a long race kept the card busy until it was over, and the screen could freeze.

### New targets and search options

- **Entry time + speed target:** scores the first time the car enters a box or a
  shape, by how early and how fast it gets in, with a slider between the two.
  While no run gets in, the one that comes closest wins. Its tile is next to the
  other targets on every map; choose the box or shape in it.
- **Anti-triggers:** boxes and shapes the car must not touch. An attempt that
  touches one during its time window is rejected. Add them in the new
  **Conditions** panel, where you can also switch one off, change its time
  window or remove it. They work with every search and engine, and in rooms.
- **Car pose** can switch to the fastest speed or the earliest time once the car
  is within your pose tolerance.
- **Speed** can require the speed to hold for several ticks within an allowed
  drop, so a one-tick spike (an uber) does not win.
- **Added inputs** can set a shortest and longest steering hold.
- **Collect improvements before building on the best:** with **Build on each new
  best** on, **Attempts before building on the best** lets the search make that
  many attempts from the same run, then go on from the best one it found. 0
  builds on every new best at once, as before.
- **TMUnlimiter:** replays driven with this mod and maps built with it now run
  as in the game, on every engine: blocks that were moved, turned, resized or
  come from other environments, blocks made by players (from the Blocks folder
  of your TrackMania documents, with their textures), blocks that move during
  the race (also checkpoints and the finish), magnets, clips and triggers that
  change the car, its size or its model, and the scripts of TMUnlimiter 2.0
  maps, also when a script ends the run. Maps opened without a replay are built
  as the mod builds them. The In-game and Simplified views show the same map.
  When a map uses something of the mod that ForeverTAS cannot simulate yet, or a
  block is missing, the race view says what it is.
- **Replay verdicts as the game gives them:** a replay is **valid** only when
  the game itself accepts it. When it repeats only with something the game's own
  check doesn't have (another countdown length, the map as TMUnlimiter builds
  it, your own map file, a script's random numbers...), it is valid with that
  listed. An invalid replay says why when the file shows it, for example that a
  saved state was loaded during the run. The race view, the Base panel and MCP
  give the same verdict, and `ForeverTAS --validate FILE --packs DIR` gives it
  from the command line.
- **Headless search:** run a local search from the command line, with the same
  settings as the app, and save the result without opening a window (with a
  container example).
- **Windows: the physics runs about a third faster** (the engine is now
  optimized across files, as on Linux).
- **Headless searches on CUDA or HIP** (`--search`) say when the GPU support is
  not installed and how to get it, instead of "sandbox simulation could not
  start".

### Conditions and Custom targets

- **The Conditions panel:** your rules and the anti-triggers now have their own
  panel (**View > Conditions**, next to Target). The Triggers panel only places
  boxes, shapes and car poses; which one a target uses is chosen in the Target
  panel.
- **Look back over the last ticks:** `ticks_at_least`, `ticks_ago`, `sum_ticks`
  and `max_ticks` read up to the last 0.32 s of the run, for example "a wheel on
  the ground for 0.2 s". They can also go inside each other, for example
  `max_ticks(20, sum_ticks(8, car.speed))`, which reaches further back.
- **The car's spin about its own axes:** `car.velocity.localpitch`, `localyaw`
  and `localroll`.
- **`car.pitch` goes on to 180 degrees:** when the car goes past vertical, its
  pitch keeps counting (100, 120, up to 180 on its roof) and `car.yaw` and
  `car.roll` stay as they were. Before, the pitch turned back at 90 and yaw and
  roll jumped by 180. Up to a pitch of 90 all three are as before. Rules made
  for a car on its roof or lying past its side must be looked at again:
  `car.roll` now stays within 90 degrees.
- **`car.cps` counts laps too:** every pass of the lap line and the finish is a
  checkpoint. On a map with 2 checkpoints, `car.cps = 3` is the finish, or the
  end of the first lap. Saved rules that waited for a checkpoint of a later lap
  need a higher number. `car.completed_laps` still counts laps alone. In a room,
  searches that read the car's angles or `car.cps` go only to computers with
  0.5.2 or newer.
- **Surfaces have names:** `car.wheels.frontleft.surface = surface.ice` instead
  of the number 3. The Properties and functions panel lists them under
  `surface`. (From an idea in jakubschenk's condition builder.)
- **Compare with the last improvement:** for example, require every new best to
  gain height. It works with every search (Basic, Tree and Adaptive), on the
  processor, on graphics cards and on several devices at once, and in rooms and
  groups. The same setup accepts the same attempts on a processor and on a
  graphics card.
- **Stunt points** in Conditions and Custom targets on Stunts maps, on the
  processor and on NVIDIA and AMD cards.
- **Distance from the car to a checkpoint or the finish**, measured on the car's
  real collision shape. `checkpoint(0)` is the first checkpoint: they are
  numbered from 0, as in the race view.
- **For your own Custom targets:** `first`, `entry_time` and `entry_speed`, the
  parts the Entry time + speed target is made of.
- **Tree and Adaptive** respect condition windows: a temporary best can't win if
  it breaks an Always rule later in the window. Always and Once rules that read
  the search clock or the attempt number now work in Tree and Adaptive too.

### Interface

- **Handles of a box in the race view:** all at its center, the same size on
  screen near and far, and never behind the map or the box: arrows move it, the
  squares between two arrows slide it in their plane, the cubes on the arrows
  resize it (the white one in the middle, all sides at once). The handle under
  the pointer lights up, and a drag follows the pointer exactly.
- **Boxes turn:** drag a circle around a box's handles to turn it about one of
  its axes (hold Ctrl for steps of 15 degrees; the white circle turns it about
  the line of sight), or type its **Rotation** in the Triggers panel. The box
  target, `inside(box1)`, `distance(car.position, box1)` and settings codes use
  the turned box, on every device. While a circle is dragged, the angle turned
  so far is written beside it.
- **A car pose has the same handles as a box:** arrows and squares move it,
  circles turn it (Ctrl for steps of 15 degrees). They replace its bars and
  balls, and show for the trigger being edited.
- **Boxes are easier to see:** more solid, with their edges drawn.
- **Search controls panel:** Start and Stop have their own panel, so they stay
  visible while History is open.
- **Compare with inputs:** the comparison car can come from pasted inputs, the
  current Base, a History result or a saved TAS of the same map, not only from a
  replay. Its timing can be moved earlier or later in **Graphics > Runs**
  without changing its splits or inputs, also by part of a second such as -0.35
  (with a point or a comma).
- **Number fields accept arithmetic** such as `65536/2` when you press Enter; an
  invalid expression keeps the last value.
- **Splits** show when the run enters your search triggers, next to the
  checkpoints.
- **Current Best and History** keep their result columns readable in narrow
  panels; choose the columns, and Copy stays visible in Current Best.
- **History** shows the recorded time first, lists the newest restarts first,
  remembers how you sorted it, shows the car's speed at the scoring tick (Point,
  Box entry, Pose), and how many metres a missed Distance result had left.
- **Trajectory trail:** show only the part of the path just before the playhead
  (0 shows the whole path).
- **Wheel lock** can take its anchor from a collision corner you pick in
  Wireframe.
- **Help for Custom targets** with examples for weighting several goals and for
  a pose with its approach direction.
- **Small windows:** in a window smaller than 1420 × 820 pixels, the panels,
  menus and text are drawn smaller, so your layout still fits and keeps its
  shape. They grow back with the window, up to the zoom you chose in the View
  menu, and never get smaller than 70 %. The same window size always shows the
  same layout, after a restart too.

### Graphics

- **Wireframe over textures:** the collision lines on top of In-game and
  Simplified graphics, without switching modes. Over In-game they are the
  Wireframe view's own: each edge coloured by how many triangles meet at its
  ends, and the edges of moving blocks move with them.
- **The real car in Simplified:** **Graphics > Use the real car model** shows
  the Stadium car instead of the simple shape.
- **Large In-game maps** need less processor time per frame, with the same
  image.
- **Simplified** no longer shows the editor helper next to booster ramps, holes
  and grey strips in dirt hills, or spikes on dirt. Wire nets are see-through
  instead of solid, dirt roads are brown instead of grey, and other cars show
  above the water on Bay, Coast, Island and some Rally maps, also where the map
  has glass or roofs.
- **Race view, Neutral** no longer shows what only the map editor shows of a
  block, such as a checkpoint's arrow and frame. The game does not draw them.
- **Building from source includes the In-game view:** its module is now part of
  ForeverTAS and is built against ForeverViewer at a pinned commit, the same way
  releases build it (`-DFOREVERTAS_BUILD_RENDER_MODULE=OFF` leaves it out).

### Voice (experimental)

- **Voice module 0.5.0-preview.70 is bundled.** It understands more ways to say
  steering holds, speed holds, pose goals and the other new settings, and sets
  them without starting a search.
- **New by voice:** the Entry time + speed target and its slider; anti-triggers
  go to the Conditions panel; conditions can ask for the car's spin or the last
  ticks; graphics options, comparing with inputs and the Search controls can be
  set by voice too.
- **Checkpoints:** a command can use the loaded run's real checkpoint time; you
  don't have to read it out. Checkpoints are numbered from 0, as in the race
  view.
- **Comparison timing:** "delay the comparison by two seconds" moves it from
  where it is now, and Undo puts it back.
- **Parakeet** recognizes more search words, and a plan can set a Distance
  target with an exact time.
- **Guided actions** open the right panel, and Review stays open when you click
  Apply or press Ctrl+Enter.
- **Questions and unclear readings** are less likely to change something or
  start a search by mistake.
- **Voice updates now install.** Until now (0.5.0 and 0.5.1), every downloaded
  voice version was refused and the bundled one stayed in use.

### Fixed: closing, saving and crashes

- **Linux with an NVIDIA card on Wayland:** closing the window could hang for
  good. It now always closes.
- **Windows:** closing now finishes the last save before the app ends. Before,
  it could leave a temporary file (`tabs.json.XXXXXX`) in the results folder;
  leftover ones are deleted at the next start.
- **Damaged files** (maps, replays, packs, car and block files) are refused with
  a message instead of crashing the app or filling the memory.
- **Crashes leave a crash report in more cases:** a stack overflow, an abort,
  and a failure on any thread on Windows. A Windows report keeps every line,
  whatever your user name is.
- **A search no longer stops when its results can't be saved** (a full disk, a
  disconnected drive): ForeverTAS keeps trying, tells you once, and a failed or
  stopped search keeps its best in History.
- **After a crash, History brings back the last saved best**, marked as
  recovered.
- **Open tabs that can't be saved** are reported and saved later. Tabs on a
  results drive that comes back after the app started are kept, and draft inputs
  in a tab without a map are saved when the app closes.
- **Two windows** no longer save over each other's setups and settings; only one
  window opens per results folder, and an open window is no longer reported as a
  session that crashed.
- **Typed values are kept** when you switch tabs or close the window, and Undo
  keeps linked input windows, the automatic device choice and the base shown.
  New random seeds are no longer an undo step.
- **Closing a tab or the app** never cuts off a background task or waits on it.
- **Linux:** the memory used to load a map is given back once the map is in, so
  memory use no longer grows with each map you open.

### Fixed: searches and results

- **An attempt ends with its finish on every device.** On a graphics card,
  searches for speed, a point, a car pose, the distance to a checkpoint or the
  finish, a box, a shape or gates went on scoring the car while it rolled on
  after the finish, when their time window reached past it. On a processor they
  always stopped at the finish. Such a search can now give another result on a
  graphics card than before, and a best that you saved from after the finish is
  not reached again.
- **Several checkpoints at the same moment:** a Checkpoint time or Distance
  target set to any of them now finds it on a graphics card too. The search
  ended there without a result.
- **Finish time on a graphics card:** of two runs with the very same time, the
  one with fewer inputs now wins, as on the processor.
- **Checkpoint distance:** when the car had touched the trigger without the game
  counting it, a search on the processor no longer looked for deeper touches
  later in the run, and History showed that result as a time.
- **The countdown:** some replays left their recording at the start on maps
  where the car already rolls during the countdown. Each replay now uses the
  countdown it was recorded with.
- **Exact GPU searches on Stadium maps** match the processor there (the
  collision flags were missing).
- **AMD, Distance around walls** measures along the route again instead of
  straight through walls.
- **GPU searches no longer insert Gas** on segments that only use digital
  inputs, and Race exports keep the same control timing, including inputs
  between ticks.
- **More replays open:** United's own medal replays and replays from before
  Forever give their inputs. A replay that holds no inputs now says so.
- **A pass can change the steering by up to 131072** (2), from full left to full
  right. It stopped at 65536 (1).
- **Results of searches in segments** (Adaptive escalation, Tree) no longer show
  `rel left` and `rel right` lines that do nothing.
- **Telemetry and the Conditions preview** show the burnout (`car.burnout`,
  `car.burnout_phase`) and the distance to a wheel's shape. Searches always read
  them right.
- **Basic** shows the car's state at the tick that earned the score, not at a
  later tick.
- **A Custom target's result** keeps the time and car state of the first tick
  that reached the score, on every engine.
- **Tree search** keeps its shared segments on physics ticks even when your
  window starts between two ticks.
- **Tree search and Adaptive escalation** on a graphics card could put back the
  wrong steering or gas after a changed part, when the run had used the keyboard
  or an analog input before it.
- **Exact physics on the processor** could miss a light touch with a very thin
  part of a block.
- **Exact physics on the processor** could find a contact the game doesn't have,
  or miss one, when the car only just touched an edge. This was very rare: none
  of the replays we checked had it.
- **When a map's script makes the Stadium car larger,** exact physics on the
  processor now uses the larger car for its contacts too.
- **Building from source with GCC 13.3** no longer stops at an error in the
  exact physics for the processor, and ForeverValidator builds with GCC for
  Windows (MinGW) again.
- **Searches keep the right map loaded,** Tree and Adaptive keep the car at a
  Custom target's best tick, and GPU searches recover when a buffer did not fit.
  Stunts searches on the GPU re-run lost attempts with their points.
- **Distance around walls** uses a bounded amount of memory.
- **Input exports** are no longer empty when an inactive finish marker is
  present. Extra analog steering is only removed from Race results when playback
  stays the same.
- **Replay extraction** no longer overwrites Base edits you made while it ran.
- **A file that can't be opened** says why in plain words, for example that
  blocks of its map are missing.
- **Run and settings codes:** run codes over 3 hours are refused before
  simulating; settings codes keep the defaults they were made with; replays keep
  their controls when key and analog input share a tick.
- **Conditions and Custom targets** accept more valid scripts (a `let` vector in
  `distance()`, a `let` as the target value, values missing on some ticks) and
  refuse scripts that would grow without limit.
- **CPU speed searches** skip simulating attempts that would drive exactly like
  Base, with the same attempt counting and stop rules.
- **GPU modules** are replaced when their contents change, and a GPU fault names
  the device that needs a restart without marking the others unavailable.
- **Distance and Checkpoint time** list every checkpoint of the map to pick,
  also when the shown run reaches none. The number of checkpoints still before
  the target was one too low in the results, and the line under the target said
  "Reached" for any checkpoint the run touched.

### Fixed: interface and graphics

- **Floating panels** no longer jump when clicked, are always in the same places
  in a window of the same size (also after a restart), and their header buttons
  bring them to the front. Long menus reach their last row at any zoom, and the
  guided cursor opens panels whose tab or section is hidden.
- **History** no longer jumps to its top when a restart comes in while newest or
  best is sorted first.
- **Up and Down** go to the right column after typing or deleting a character in
  the telemetry, a custom target's script and other text boxes.
- **Menus** (tabs, History rows) act on the item they were opened for, the close
  question names the tab it closes, and Ctrl+Q quits on Windows.
- **Triggers:** the fields edit the trigger you are editing, a shape's outline
  stays on its own shape while you draw it, and a trigger another tab's target
  uses is not removed.
- **Keyboard layouts:** number fields accept a decimal comma, camera and race
  keys work on every layout, and trigger names with accents work in Conditions.
- **Pose editing** keeps the orientation when copying a nearly vertical pose,
  and dragging yaw wraps smoothly past 180°. See-through pose targets no longer
  show dark bands where the car's rails cross.
- **Panel tabs** that don't fit in their group's header go on to a second row,
  so every name stays whole, also in a collapsed floating group, and a panel
  alone in a group is never narrower than its name. Panels shown as side tabs
  keep their full width next to the tabs, so their text is no longer cut.
- **Graphics** scrolls when its panel is short, so the trail setting and the
  list of overlays can always be reached, and a slider's label goes above it in
  a narrow panel instead of a word per line.
- **Playback** tips name the key that is bound (Faster showed empty brackets),
  and follow a key you change.
- **Custom targets** without an end time show "search end" instead of 0.00 s and
  draw their window to the search's end in the race view, and Scripted telemetry
  names the target in use (Entry time + speed, or your own) instead of "Custom".
  Its panel is as tall as its lines.
- **Speed overlays** hide the alignment arrow and cone when alignment is off.
- **Inputs** keeps your scroll position and line when the Base inputs change in
  the same tab.
- **The Conditions caret** stays in the right column when you move down after an
  edit, and dock headers no longer disappear when you click their edge.
- **Graphics:** switching maps, closing during a load and low graphics memory no
  longer leave a half-loaded map. Savestates stay with their map, a rewind
  always ends, and shader and light-map caches are written whole and kept to a
  bounded size.
- **Video export** asks before it replaces a video, and closing the app ends an
  export cleanly.
- **Video export on a computer where Vulkan can't start** (for example Windows
  without a graphics card) says so in plain words instead of showing a Vulkan
  error code.
- **Windows paths** with letters outside your Windows code page (Packs, replays,
  caches, workers) open correctly, and a result file never gets a reserved
  Windows name.
- **A12 Guided First Run** finds more Steam installations, including the
  original TrackMania United folder.
- **Code panel:** when the debugger itself (LLDB) stops, it says so and that the
  simulation was not at fault. A pause where the engine has many variables shows
  their values at once; it took about 10 seconds, and the next step waited for
  it.
- **Splits** update only the rows that change, much faster with many boxes.
- **Voice:** the microphone's "Ready", "Loading" or "Muted" no longer lies over
  the buttons beside it.
- **Conditions:** the anti-triggers are below the rules.
- Panels such as Target could be open in the View menu and nowhere to be seen:
  in older versions a click on the top edge of the panel in front hid the tabs
  of its whole group. Tabs hidden that way come back; View > (the panel) >
  Header still hides a header.

### Fixed: updates, rooms and connected apps

- **Updates:** the app always comes back after an AppImage update, a Windows
  update goes through while an AI assistant is connected, old installers are
  deleted, and a GPU module that can't be loaded says so instead of downloading
  again at every start.
- **Voice control:** holding the talk key no longer cancels a guided visit; text
  that is too long or a request that is too complex is refused with the reason
  instead of turning the voice module off; a busy window keeps always-listening
  on; and only a checked module version is loaded.
- **Rooms, groups and TAS together:** searches end when they should and only
  then, a lending computer survives malformed messages, a computer that drops
  out keeps its best, other people's names and settings are shown as plain text
  and never move your own triggers, and a computer lent to several groups is
  judged per connection. The new targets and conditions work in rooms with
  computers on 0.5.2.
- **Stop in a room** ends within 3 s when a computer no longer answers; the
  search stayed on "Stopping". After Stop, the status no longer goes back to a
  stage such as "Applying baseline inputs".
- **Remote Stop** cancels a slow worker and gives control back instead of
  leaving either side waiting.
- **AI assistants (MCP)** see when ForeverTAS closed and find it again when it
  runs, and two requests with the same number each get their own answer.
- **Long voice sessions** reuse their temporary memory.

## 0.5.1

### Fixed

- AMD graphics cards: searches with conditions ignored them, and stopped with "The GPU and the CPU got different
  results".
- Pass time windows: a typed time could revert to the old one on Enter.

## 0.5.0

### New and improved

- **Voice control (preview), on your computer:** hold V or the microphone at the
  end of the tab strip and say what to
  do: "start the search", "go to the second checkpoint", "set a box target
  5 m in front of the car, 5 by 2 m, and the time window to 6.3 to 7 s". A
  request of several parts is one undo step; changes that are hard to take
  back ask first. Speech is recognized by ForeverTAS's own engine, on your
  computer: nothing you say leaves it. The English speech model (142 MB)
  downloads the first time, after you agree. Ctrl+E opens typed commands.
  Optional always-listening mode ends a command on a pause; V mutes instead.
  Choose the mic, hold/toggle, pause and cursor feedback in Voice preferences.
- **Voice control gets better between releases:** what you say is understood
  by a voice module that updates by itself, checked against ForeverTAS's
  signature and its own tests before use. **Edit > Preferences > Voice**
  lists its versions with their changes: Latest compatible, or keep one.
- **MCP:** `list_capabilities` lists what the app can do, with its argument
  types, for MCP clients and voice modules (`--export-capabilities FILE`
  writes the same list).
- **Time windows on two bars:** a target's or pass's window shows over the
  run's inputs, checkpoints and the time shown. The thin bar is the whole
  run: a click puts the window there and a drag carries it, its length
  kept, so even on a long run it never resizes the window by accident. The
  bar under it shows the window up close with its times, where its ends are
  dragged; after grabbing an end, ← and → move it a tick (Shift: ten). The
  start and end can still be typed (m:ss too), a small clock in each sets it
  to the time shown, and **⋯** has Full run, Now to end and Until the
  search's end.
- **Each group of panels your way:** a group's layout button shows its
  panels as tabs across, tabs down its side, or stacked sections that open
  and close (the open ones share the height). A panel's **⋯** moves it into
  another group or a group of its own, or closes it; dragging a tab, side
  tab or section header still works.
- **Simpler forms** for every target, pass and search: choices of two to
  four side by side, a lowest and highest value on one row, a card per
  input (steering, accelerate, brake) in the passes that treat them alike,
  and what is needed less often under **More**, whose line says what you
  changed. Codes like "(-1 = any)" became plain choices. Checkpoint time
  and Distance list the shown run's checkpoints with the time it reaches
  each: a click picks one (the finish is Finish time's, or Distance's).
  Rows fit the panel: titles go above their choices and fields get
  narrower instead of being cut off at the panel's edge.
- **Triggers:** one line each, its glyph lit when the target uses it, its
  editor opening under it. x, y and z are separate fields; every number field
  changes by dragging it sideways (Shift: finer, Ctrl: coarser) or takes a
  click to type. A car pose's yaw, pitch and roll are dials showing the car
  from above, the side and the front, with the car's or camera's rotation
  and a reset beside them.
- **Search panel:** the search algorithms as tiles, physics as a strip, the
  search's end as a bar like a window's (the preview fainter after it), with
  **Extend** beside it when a window goes past it, restarts as one switch
  per limit, each a sentence with its value, new seeds on each Start under
  **Advanced**, Setups and the settings code in one menu.
- **Compact** is a denser design instead of a smaller one: same text size,
  shorter controls, no section frames, titles or explanations.
- **Saved targets and conditions:** `let NAME = VALUE` names a value in a
  script. **Save as a target…** and **Save as a condition…** keep a script
  for every map and choose which of its numbers you change each time
  (number boxes or sliders); the others stay fixed. A saved target is a tile
  of its own (its bin deletes it, after asking); a saved condition goes
  into the rules as a block and shows as a chip with its inputs.
- **One name each:** Speed, Stunt points, Finish time, Checkpoint time,
  Distance (to a checkpoint or the finish), Box or shape (one tile for boxes
  and shapes), Car pose and Custom; the passes Smooth steering, Added inputs
  and Removed inputs. The tiles, menus, manual and messages all use them.
- **Times in seconds and steering in its native units (±65536)** by
  default (Edit > Preferences changes them).
- **History** lists the map's searches, one row each: when it ran, its
  target, its best result, its restarts and how many of them gained. Click
  a search to see its restarts; **← Searches** goes back. Searches no
  longer mix in one list. Sort by best to compare them, or filter them by
  words.
- **Wireframe view:** the lines are coloured by how many triangles meet at
  their ends, from blue (a few) through green and orange to red and pink
  (128 and more), where uberbugs like to happen. On a dark ground, two
  pixels wide. What only the map editor shows of a block (a checkpoint's
  arrow and frame) is no longer drawn. The lines are made when you pick
  Wireframe, not at every map load. On Stadium maps the huge sphere around the stadium is left out;
  **The sphere around the stadium** (under Render) draws it.
- **Conditions over a stretch of the race:** `always 2.0-4.5: rule` must
  hold on every tick of the stretch, `once 3-5: rule` on at least one; a run
  that breaks one has no score. Every engine, except Tree search on the CPU
  for now.
- **The whole run beside the timeline:** a thin strip shows the run at once;
  hovering shows the time a click goes to, a click jumps there exactly (whole
  ticks a pixel), and holding while moving away from the strip goes finer,
  down to single ticks.
- **Speedometer** and **Gear and revs** panels (View menu, closed at
  first): the shown run's speed in big figures, and its gear with a revs bar
  up to the engine's top.
- **Space around panels** (View menu, on at first): turned off, docked
  panels sit edge to edge, square, without the floating look.
- **Keep panels in place** (View menu): panels can no longer be dragged
  elsewhere, floated or docked; turning it on moves nothing. Off by default.
- **Edit the target's trigger in place:** **Edit** beside the Box or
  shape or Car pose target's list edits the chosen trigger right in the
  Target panel, handles in the race view included.
- **Wheel distance in scripts:** `distance(car.wheels.frontleft.geometry,
  (x, y, z))` measures from a wheel's collision shape (where the body and
  that wheel's suspension have it) to a point, in conditions and custom
  targets, on every engine.
- **Every car value of the previous tick:** `car.prev.` now reads any car
  or wheel value as the previous tick left it, not only the position,
  speeds and angles: `car.wheels.frontleft.groundcontact = 1 and
  car.prev.wheels.frontleft.groundcontact = 0` holds on the tick that wheel
  lands, `car.prev.gear < car.gear` on a gear change. On every engine; a
  search on a graphics card reads up to 8 different ones.
- **Comments over several lines** in conditions and custom targets:
  `/*` starts one and `*/` ends it.
- **Car pose: Lock wheel**, for editing (the target doesn't use it): click
  a wheel of the little car to keep its lowest point where it is, or on a
  point you type: turning the pose then turns the car about it, so the
  wheel stays on that point.
- **Back to an older base:** in a TAS's lineage (TASes panel), **Make it
  the base** on a revision makes its inputs the base again, as a new
  revision; the later ones stay in the lineage.
- **Car pose:** **Down to the ground** lowers a pose until the car rests
  on what is under it (a wheel touching), keeping x, z and the rotation.
- **Free camera:** Page Up and Page Down move it up and down as it looks,
  like the game's free camera, and the mouse wheel changes its field of
  view (70° at first, as in the game; remembered).
- **Compact panels:** a panel's header has a Compact button, panel by
  panel. The Inputs panel,
  docked wide (time across), puts its time, tick and colours on one line
  instead of a two-line header and a strip of colours below the timeline.
  The race view no longer repeats its title.
- **Remember my choice:** opening a map or replay into a tab that has
  something (which TAS, which tab), replacing the base inputs with a
  replay's, and closing a tab that is searching can each be answered once
  for all. **Preferences > Questions** lists the answers to change them or
  ask again.

### Fixed

- The Splits panel no longer appears and disappears as a run plays past its
  first checkpoint (it moved the race view and the other panels each time):
  it stays, and says what it will show until the first checkpoint.
- Distance around walls: near a floor the quick way missed a shorter route
  coming into sight (up to 1.4 m too long for a tick or two); it now tries
  those routes too, on the processor and the graphics card alike.
- Runs shown in the race view now all end at the Preview extent: with
  "After the last input", each run (a search's best, a Results or History
  row, a TAS revision, pasted inputs) runs to its own last input plus that
  time, not to the base's end or the search's; a kept drive is cut there.
  A run still stops at the finish.
- Car pose: the yaw and pitch dials turned the car the opposite way from
  the world; the rotation's buttons sit in a row like the position's.
- The Speed target drew its direction arrow even when no direction was
  used: it shows only for speed along a direction, or when only runs
  heading that way count.
- ForeverTAS took up to a minute to open with a long History: it read
  every saved restart of the map before showing the window. History now
  reads nothing until it's shown, then only the list of searches, and a
  search's restarts when you open it.
- In-game: cars and targets behind the In-game car showed through it. The
  car now hides what is behind it.
- In-game: the car jittered against the camera while a run played or was
  driven, worst with the game's cameras (keys 1, 2 and 3): In-game moved it
  a millisecond at a time while the camera moved smoothly. Driving also
  restarted the game's cameras at every tick.
- Menus and drop-down lists still answered the mouse late on some PCs:
  each item the mouse passed over kept the whole window drawing for up to
  two seconds.
- Windows: the code boxes (Conditions, the base inputs...) and the figures
  were in a proportional font, so Up and Down landed a letter off in the
  line above or below. They are in Consolas now.
- A finish search whose passes all start after the base run finishes now
  stops at once and says so ("Move a pass's start before 21.36"). It used
  to search for nothing on the CPU, and on a graphics card it failed saying
  the run reached physics the GPU does not support.
- Checkpoint numbers over the race view showed only while the Distance
  target was picked. They now show whatever the target, and the checkpoint
  the Distance or Checkpoint time target aims for
  stands out.
- The Distance target could read 0 m without the run ever finishing (or
  taking the checkpoint): it measured the car at the end of each tick, with
  its wheels at rest. It now measures where the game looks for touches
  (within the tick, before a bounce, wheels where suspension and steering
  hold them, only the trigger's sides the car can touch), and a car
  overlapping without the game counting it reads below 0 m, so searches
  keep pushing in.
- In-game and Simplified drew only the sky, without a word, when the Packs
  folder picked was a copy without the game's GameData folder beside it.
  The race view now says what to pick, and draws the map as Neutral does
  meanwhile.
- On Linux desktops, AMD GPU searches now leave some compute units for drawing.
  This helps the race view and the desktop keep updating during long searches.
  If you already set a ROCm compute-unit mask, ForeverTAS leaves it alone.
- Windows: Radeon RX 5000 and RX 6000 cards couldn't search ("HIP runtime
  reported no HIP-capable devices"): the HIP runtime ForeverTAS brought
  doesn't run them. ForeverTAS now uses the one your graphics driver
  installed.

## 0.4.7

### New and improved

- **History:** a row's details and right-click menu have two new menus to
  go back to a search. **Setup it searched with** puts the setup that
  search started with into this tab (passes, target and its place,
  conditions, search, search end, autorestart and physics, with that
  restart's pass seeds), saves it as one of your setups, or copies its
  settings code. **Base it searched from** shows the base inputs that
  restart started from in the race view, copies them, or makes them the
  base. Searches from before this version didn't keep their setup; their
  base is there as long as their TAS is.
- **Eco mode** (Graphics, under Render), for graphics cards with little
  memory: In-game loads only when you pick it, never by itself. ForeverTAS
  starts in another view, the cards of tabs, TASes and History rows show
  runs from above, and In-game lets go of its maps when you pick another
  view. On by itself on a graphics card with less than 4 GB of memory.
- **Triggers panel** (View > Triggers, next to Target): the map's boxes,
  shapes and car poses with the names conditions use. They are added,
  placed, sized, drawn and turned there (and with their handles in the race
  view while the panel shows); a target only picks the one it uses.
- **Conditions name the map's boxes, shapes and car poses:** `inside(box1)`
  holds while the car is in that box or shape, with any target, and
  `distance(car.position, shape1)` is how far it is (custom targets too).
- **Boxes, shapes and car poses belong to the map:** every tab and TAS on
  it has the same ones (each tab picks the one its target uses). A tab's own
  ones from before join the map's, and a settings code's never change the
  map's: a different one of the same name comes in as "Box 1 2".
- **A pass keeps each type's settings:** switch it to another type and
  back, and the settings you had come back (settings codes carry only the
  type it has).
- **Passes in the race view:** a new pass is shown or hidden like the pass
  before it (Graphics, Modifiers), so hiding pass 1 keeps the next ones hidden.
- **In-game** is closer to the game: it draws every material with the
  game's own shader programs, water, particles, falling leaves and car glass
  included.
- **MP4 export** shows how many frames it draws per second and the time
  left.
- **More AMD cards search on the GPU (HIP):** every Radeon from the RX 5000
  on, the RX 6000 included, and the Radeon graphics built into recent Ryzen
  processors. With two AMD cards, searches use the stronger one.
- **Properties and functions** (under Conditions, custom targets and
  scripted telemetry) folds to its header: click it to hide or show the
  list. It stays as you leave it, and Ctrl+Space shows it again.
- **Taller text boxes:** drag the bottom edge of a text box to make it
  taller or shorter: the base input script, Conditions, a custom target's
  script, Gates, scripted telemetry, the best inputs and History's inputs.
  Each keeps its height; double-click the edge for the usual one.
- **Codes hidden for streaming** (Preferences > Remote): your machines'
  code, the command with it and the groups' invites show as dots until you
  click the eye beside them, and stay as you leave them. Copy still copies
  them, and a new **Copy code** button copies the code alone.
- **Help > Check for updates** looks for a newer version whenever you like.

### Fixed

- Updates weren't offered on most computers with an NVIDIA or AMD graphics
  card, since 0.4.2: the check at start was cut off by the graphics card's
  own check. From this version on they are offered; from an earlier version,
  download this one by hand once.
- Long searches made ForeverTAS take more and more memory (gigabytes over a
  night), and the window could then freeze for minutes when a menu or
  drop-down list opened. The blurred panels behind menus and lists are now
  made only while one is open.
- Menus and drop-down lists answered the mouse late on slower graphics
  cards, above all during a search: the window drew every panel again and
  blurred it for each frame while one was open. The blurred panels behind
  them are now taken once a second.
- Target: clicking the target in use turned its button off, and two
  targets could look chosen at once. Only the target in use is lit now. The
  whiteboard's tools had the same fault.
- GPU searches could stop after running a while because the graphics card
  had too little free memory: it happened when a new best was taken while
  other programs used more of the card, or when the best needed more memory.
  They now go on with the largest batch that fits, and go back to the full
  batch once the memory is free again. A batch that did not fit used to
  halve the batch size for the rest of the search; now it is only as much
  smaller as it has to be.
- GPU searches on a bug finish stopped at once ("The GPU and the CPU got
  different results"): when the car touched a wall as it crossed the line,
  the GPU put the finish a few microseconds earlier than the CPU.
- Scripts copied to TMInterface steered differently there after the
  steering keys were released: ForeverTAS now writes `steer 0` at that
  moment, as TMInterface needs.
- When the graphics card stopped and the system restarted it, the window
  stayed frozen until ForeverTAS was closed. It now draws again within
  seconds, and In-game and the cards' pictures load again.

## 0.4.5

### New and improved

- **Devices:** Search > Devices replaces the physics backend list. Each
  device has a row: this computer's CPU, each graphics card ForeverTAS can
  search on, and the other computers of your room or groups. Tick several
  and one search runs on all of them at once, each row showing its speed
  and the other tabs searching on it.
  A row opens on its own settings (the CPU's worker threads and physics
  engine, a card's attempts at once). Each tab keeps its own ticks; a tab
  from before opens on the backend it had.
- **History:** the running search's row can be copied, shared and kept,
  and shows its inputs, like the rows of searches that ended.
- **Driving:** the Manual driving panel has a Stop driving button, and Play
  pauses and resumes a drive.
- **Autorestart:** tick any of after a time, after a number of attempts,
  after a time without a better run (new), and when the best reaches a
  value: the first one reached starts the next restart. A tab from before
  opens with its mode ticked.
- **Conditions:** now in the Target panel, under the target. The race
  view's Conditions line colours each value by its own line, and Evaluate
  base names the line that never holds where the target looks.
- **Duplicate** (a tab's menu) makes a TAS of its own, branched from the
  tab's base, so changing one no longer changes the other. A second tab on
  the same TAS opens from the TASes panel, and its base says when another
  tab's search restarts from it.
- **Setups window** (Edit > Setups, or Manage setups in the Search panel's
  Setups menu): your setups and the built-in ones. A setup sets some parts
  of a tab (passes, target and its place, conditions, search, search end,
  autorestart, physics); using it replaces those and leaves the tab's
  others. Each part has a page that says whether the setup sets it and what
  that does, with the panels' own settings to edit it, saved as you go.
  While it is open the race view shows the setup's target, and the tab's own
  settings and Start wait. Built-in setups can't be changed: make a copy to
  edit, and hide the ones you don't use from the Setups menu with their eye.
- **Preview extent** reaches 3 s after the base's last input by default, so
  the race view follows the base as it grows; the time after is changed in
  the same field, and **At this time** keeps a fixed time as before.
- **Preview:** a moment after each change to a setup, the base run is
  scored and 16 attempts the passes make from it are tried: Results says
  the base's score and the best attempt's, and the race view draws the
  attempts faintly, greener the better.
- **Preferences > Results:** where results are saved, their file names and
  the improvement sound, moved from the Search panel: they apply to every
  tab.
- Ctrl+Y redoes. In the base's box, Ctrl+Z takes back the base's last
  change (a kept result, a run used as base) once nothing typed is left to
  undo. The Conditions and Scripted target boxes wrap long lines. Results'
  copy button shows a check mark. History's preview starts 2 s before its
  search's passes. Clicking a box or pose of another target in the race
  view no longer switches the target. Input scripts take TMInterface's
  times in whole milliseconds (`78130 steer 65536`).
- **MCP:** configure_search takes `devices` (cpu, cuda, hip, remote, ticked
  together), the GPU's attempts at once, the autorestart limits and the
  preview extent (`preview_after_last_input_ms`); get_status gives each
  device's speed.
- **Older processors:** processors without AVX2 (the Intel Core i7-2600
  and other Sandy Bridge or Ivy Bridge, AMD FX) now take the fast collision
  path of CPU searches, which ran on AVX2 only; in our tests that path makes
  CPU searches up to 1.4 times faster. Processors without AVX take it too,
  as SSE2, for a smaller gain. The results are the same bit for bit.
- **Conditions:** `car.burnout` is 1 while the car is in a burnout
  (spinning, a donut, or fading out of one), and `car.burnout_phase` says
  which: 0 none, 1 spinning, 2 donut, 3 fading out. Both work in custom
  targets and telemetry too.

### Fixes

- A custom target's time (Results' "At") was the end of its time window
  instead of when the best was reached: with `max car.y`, the moment the car
  was highest. It is now that moment, on the CPU and the graphics card, and
  the race view and telemetry show the car there. With several objectives,
  it is when the first one reached its best.

- Searches on the graphics card with the Distance target set to the finish
  stopped with "The GPU and the CPU got different results" as soon as a run
  reached the finish (most often when hunting a bug finish). A run that
  reaches the finish now counts the tick it does so, on the graphics card
  and the CPU alike, as the Checkpoint time target does. Precise finish
  time remains the target that times a finish within its tick.
- When the graphics card and the CPU disagree on a run, its inputs are no
  longer lost: "Keep inputs" makes them your base, "Copy inputs" copies
  them, and the details say what each one got.
- ForeverTAS closed when In-game drew its first race with some graphics
  drivers (an AMD driver from 2022 among them). The first race on a new
  driver is now drawn apart from the window: if the driver crashes there,
  In-game draws without the shader code it crashed on, and if it still
  crashes, Simplified shows the race and Graphics says to update the driver.
- A search with Approximate physics on a run it cannot follow (water, dirt
  slides, unusual collisions) said the graphics card did not support it and
  to search on the CPU, even on the CPU: it now says to choose Exact physics.
- When approximate physics never reaches the end of your base run (it gives
  it no score), the search stopped at every Tolerance with a message saying
  to raise it. The message now says no Tolerance helps there: drag Tolerance
  to Off (the far right) to search anyway, or use Exact physics.
- While driving, In-game could show the car somewhere other than where it
  was driven, with the camera looking at the empty spot. It happened after
  taking over twice at the same moment: a key pressed, released and pressed
  again in one tick counted as released for In-game. The same went for
  video export, taking over a run you watch, and a state saved on it.
- On Linux with an AMD card that also drives the screen, a search could
  pick batches bigger than the card had room for beside In-game, the
  desktop and a browser: the card then searched up to twenty times slower
  until ForeverTAS was restarted. Batches now fit in the memory the card
  really has free.
- On Windows, after ForeverTAS lent this computer (to a group, the public
  pool, or someone in TAS together), Chrome, Spotify, Steam and other apps
  built on Chromium showed a white window and closed when started, until the
  next restart. Lending no longer does this.
- On Windows, ForeverTAS could stay running in the background after its
  window closed, and the In-game check could hang as it ended, which turned
  In-game off. ForeverTAS now ends at once when it has saved everything.

## 0.4.3

### Fixes

- Lending a graphics card from Windows (TAS together, groups) always failed
  with "the graphics card can't be lent: ... (not built in)": the lent
  search did not find ForeverTAS's GPU support.
- Searches in TAS together failed with "The game files could not be read."
  when someone lent from Windows a PC whose game folder Windows keeps closed
  to apps (its permissions could not be changed). Lending now reads the
  game files whatever the folder's permissions. A lent PC that still cannot
  read them says so on its Remote page and lends nothing.
- In TAS together, a lent PC that fails during a search no longer ends the
  search: the other PCs carry on without it.

## 0.4.2

### New and improved

- **Approximate tolerance:** with Approximate physics, Search > Physics has
  a Tolerance slider: how far the approximate score of your base run may be
  from the exact one before the search stops (1% by default, up to 50%, or
  Off).
- **Small screens:** a first start on a laptop's screen opens maximized,
  Playback is docked under the race view and Scripted telemetry starts
  closed, so they don't cover the car. Until you arrange the panels, the
  default layout follows the window's size.
- **Menus:** File, Edit, View and Help open with Alt and their underlined
  letter.

### Fixes

- In-game showed a black picture on some PCs (laptops with two graphics
  cards among them): the window now draws on In-game's own Vulkan device,
  so its frames no longer pass between graphics APIs. Where In-game's device
  cannot start, In-game is not offered and the view opens in Simplified.
- In-game stayed on "no map is loaded" after a frame failed: it loads the
  map again by itself.
- In-game froze the window for 4 to 6 s on a map's first frame: that frame
  is now made in the background.
- In-game could freeze ForeverTAS while driving, on AMD cards.
- Short freezes of the window (opening the app, saving tabs and TASes, a
  busy disk, gamepads, opening the conditions editor or the History): that
  work no longer runs on the window.
- Each search's start loaded the whole map again (2 s, up to 38 s on a slow
  computer), and Stop waited for it: searches start at once, and Stop right
  after Start ends the search.
- Open and Save dialogs could open behind the window (Windows, and Linux on
  Wayland).
- Start, Open and the run list did nothing while driving: they end the drive
  (kept as an attempt) and go on.
- Start and Evaluate base used the base inputs from before what you had just
  typed.
- A stopped GPU search's best run had no frames in the race view, and the
  race view stopped playing when a new best was shown.
- After a new base, the game cameras stayed where the old car was.
- Floating panels drifted away from the race view when the window changed
  size.
- At the end of a list, the mouse wheel did nothing: it scrolls the panel.
- Undo took back layer visibility, colours and the render mode along with
  the input edits (it could hide the car).
- "Best run produced no viewable frames" was shown when nothing improved.
- A CPU search with as many worker threads as the computer has (or more)
  froze the window: searches now run just below normal priority, and Worker
  threads warns when it asks for more threads than the computer has.
- GPU searches were refused with "not enough free memory" while a smaller
  batch would have fit: less memory is held back (6% of the card, at least
  512 MB), and the message gives the numbers and mentions In-game's maps.
- A search that stopped making progress (a graphics card that stopped
  responding) kept showing "Searching...": after two minutes it says so, and
  the log says where each thread waits.
- On a graphics card that also shows the desktop, a GPU search on a long
  run froze the whole screen for seconds at a time (AMD cards on Windows),
  until the graphics driver reset the card ("HIP search batch status:
  unknown"): the card now works in steps of about 30 ms, so the screen keeps
  drawing and Stop answers within one step. If a driver resets the card
  anyway, the search says so, and the card is not used again until
  ForeverTAS starts again.
- A search with a group waited at "Applying baseline inputs to CUDA..."
  while no computer of the group searched for it: it now says it waits for
  one, and why one may not join.
- A lent graphics card that does not start in the lending sandbox was left
  out silently: the group shows why, and that CPU threads can be lent.
- Lending in TAS together failed on Windows ("this worker cannot write the
  replay").
- Stopping a search with a group took 30 s when one of the group's
  computers did not answer: the search now ends within 3 s, and a computer
  that ignores a stop is no longer given the next search.

## 0.4.1

### New and improved

- **Simplified view:** replaces Textured: the map in its textures' colours,
  light enough for any computer. In-game is the first choice, then
  Simplified, then Neutral; Graphics > Render is remembered.
- **Best car during the search:** the newest improvement of the search you
  watch is the Best car as soon as it is found, not only when the search
  ends.
- **Sharp, fast MP4 export:** File > Export to MP4 has a Format: AV1 (the
  default, the sharpest for the file size) or H.264 (plays on every device).
  Both keep the game's detail at constant quality. AV1 is encoded by the
  graphics card's own video encoder when its driver offers one (recent
  NVIDIA and AMD cards), several times faster than the video plays;
  otherwise on the processor.
- **Searches start faster:** the map stays loaded between searches and
  between tabs, another replay of the same map loads nothing, and each
  graphics card keeps its calibrated batch size per setup.
- **History:** the **At** column is back and sorts; Only this search in the
  row details; the list keeps its place while a search runs.
- **Build on each new best** is on by default.

### Fixes

- In-game was black on some NVIDIA systems; checking In-game could crash
  ForeverTAS on some AMD drivers (the check now runs on its own).
- In-game switched back to textures for a few frames, or longer.
- GPU searches on the card that shows the desktop could black the screen or
  reset the driver: each batch stays under the driver's time limit.
- GPU searches stopped with "no room" when the card's memory ran short: they
  go on with smaller batches, also when memory runs short mid-search.
- After a GPU error only a restart clears, every later search failed with an
  unexpected problem: the message now says to restart ForeverTAS.
- Approximate physics could keep a "best" worse than the base run, and failed
  on long runs: where it cannot follow the run, the search stops and says to
  use exact physics.
- After switching tabs, the passes and search settings (and the clock's race
  time) stayed on the first tab.
- The 0.3 search setup was lost on the first start of 0.4.
- History jumped to its top on every update of a running search.
- The telemetry and conditions editors jumped while selecting text.
- TAS together: following someone undid your own camera moves, clicks and
  drawings; any of them now stops following.
- A remote PC with another game install failed with an unexpected problem:
  it now says so.
- Driving: pressing brake while holding accelerate released accelerate; keys
  held through a restart now drive from the start.

### Removed

- The Textured view: Simplified replaces it.

## 0.4.0

### New and improved

- **Tabs and TASes:** several TASes open at once, each in a tab under the
  menu bar, on the same map or on others. A TAS is a named strategy on a map:
  its run, every result kept from it, and a default setup; each tab has its
  own setup. Two tabs on the same TAS share its base. Tabs reopen as they
  were. Results > Keep makes the best the TAS's base. See docs/TABS.md.
- **Several searches at once:** tabs keep searching in the background and
  share the CPU's threads and each graphics card equally. Graphics > Runs
  shows the other tabs on the map as ghost cars.
- **History panel:** View > History, every restart of every TAS on the map:
  its result and gain, TAS, tab, search, target, attempts, time and when.
  Filter, sort, keep a row, or start a new TAS from it. The row chosen shows
  its figures as cards and its setup as fields.
- **TASes panel:** View > TASes, the map's TASes with their best and each tab
  on them, live: new, branch at a race time, open, rename, delete, lineage.
  Cards of tabs, TASes and History rows play their run in a loop.
- **TAS together:** View > TAS together. Start a session on a map and share
  its invite, or join one. Everyone sees everyone's TASes, live bests,
  searches and History rows; go where someone is or follow them, branch
  their best, use their settings, or lend your computer to their searches.
  See docs/REMOTE.md, "TAS together".
- **Run codes and settings codes:** a map and a run, or a search setup, as one
  line of text to paste in a chat (or a text file when longer). Share run in
  Results and History, Copy settings code in Search; paste with Ctrl+V or drop
  the file on the window. A run code rebuilds the map exactly and is checked
  before it opens. Nothing changes before you confirm.
- **Built-in setups:** Search > Built-in setups: start trick, finish time,
  speed into a box, closer to a checkpoint, Uberbug and nose down (nosebug).
- **A map is everything the race reads from it:** the same track with other
  laps, another car or another play mode is another map, with its own TASes,
  History and drawings.
- **Help panel:** View > Help explains whatever you point at or edit, in
  plain words. Ctrl+M opens the manual where it says more.
- **Manual:** Help > Manual, from Getting started, with diagrams that run
  ForeverTAS's own passes and searches step by step.
- **Guided first run:** Help > Guided first run (offered on a first launch)
  opens A12-Speed from your game and walks through two searches on it, one on
  the finish and one on the start.
- **In-game, closer to the game:** a new renderer (it needs a graphics card
  with Vulkan 1.2): real-time shadows at every distance, water reflections,
  car headlights on sunset and night maps, night maps lit as night, lamp
  reflections on glossy ground, the game's bloom and clouds, turning
  windmills. The Graphics panel shows each loading step.
- **GPU search on every environment:** exact searches run on the graphics
  card on Snow, Desert, Rally, Island, Coast and Bay as well as Stadium, with
  the same results as the CPU. Approximate searches stay Stadium-only.
- **Faster approximate searches after an improvement:** a search keeps about
  the speed it had before its first improvement (it used to drop to half on
  some maps).
- **Telemetry in the conditions' language:** a value in braces is any
  expression the conditions understand (`{kmh(car.speed):1}`); saved scripts
  are converted once. New names everywhere: car.yaw, car.pitch, car.roll in
  telemetry, input.steer, input.accelerate, input.brake, race.time, map.cps,
  map.laps; new functions abs, sqrt, round, min and max.
- **Autorestart:** choose where results are saved and how each restart's
  file is named ({map}, {restart}, {date}, {time}, {result}); restart as soon
  as the best reaches a value; a Duration can count from each restart's first
  valid run.
- **Comparison car:** File > Compare with a replay plays another replay of the
  map (a world record, say) as a pink car beside your runs.
- **Panels:** the View menu has a menu per panel (Shown, Header, Floating,
  Collapsed); View > Glass look > Solid panels; glass stays readable over a
  bright race view.
- **Clearer names:** Build on each new best, Share the best every, Input
  changes, Change by and Set to, Driven runs, Race view, Use shown run as
  base, Share run, Until search end, Randomize pass seeds on Start.
- Search > Sound on improvement (off by default), Graphics > Overlays >
  Checkpoint numbers, an (i) beside each pass type and search algorithm,
  deleting a pass asks first, drop a replay or a map on the window to open
  it, MCP tools work on any tab (list_tabs).

### Fixes

- Custom (script) targets on a search with a graphics card among several
  devices never found an improvement. (From a contribution by thirkle.)
- Decimal-comma languages (French, German...) on Linux: numbers in
  conditions and custom targets were misread ((264,9.8,26) failed, 2.5 read
  as 2). Numbers in text always use a decimal point now.
- Windows: the first start could freeze for minutes loading every Vulkan
  driver installed.
- Export to MP4 runs in a process of its own: a crash there no longer closes
  ForeverTAS.
- In-game on Windows displays not on the graphics card (virtual displays):
  it said the view needs OpenGL 3.3; it now shows.
- Autorestart restarts much faster (CPU about 1.6 s to under 0.1 s, CUDA
  2.4 s to 0.5 s) and goes on when no attempt meets the target with Tree
  search and Adaptive escalation too.
- Tree search and Adaptive escalation ran without attempts when no pass could
  change the base inputs: they stop and say so.
- Distance around walls: CPU and GPU searches judge a run the same.
- A failed GPU batch says what failed instead of "unexpected twin search
  failure".
- A long preview extent shows the run while it is simulated.
- Confirm buttons of Extract replay inputs and Scripted telemetry acted
  twice; the settings code window's list ran off its side; a panel group hid
  its last tabs; custom targets had no **At**; the Current best copy button
  moved during a search; lending started without a Packs folder.

### Removed

- **Help > Check the car** and the car watch behind it: the vanishing car was
  fixed in 0.3.0.
- Tooltips that explained controls: the Help panel explains them (icon
  buttons keep their names).

## 0.3.1

### New and improved

- **Searching on other computers:** Edit > Preferences > Remote. Your own
  machines (a Google Colab or Kaggle notebook, a rented GPU, another computer)
  join with a code and search for every search started here, beside this
  computer: **Open in Colab** opens the notebook, which asks only for the code
  and your Packs folder. Every search feature works remotely, exact and
  approximate, on their GPUs and CPU threads. See docs/REMOTE.md.
- **ForeverTAS@home:** lend your computer to a group, or search with the
  computers its members lend. Make a group and share its invite, or join the
  public pool (anyone lends, anyone searches). Lent computers search in a
  sandbox, pause while you search on your own GPU, and every best they find
  is checked here before it counts. One machine can lend to several groups
  and the public pool at once, one search at a time.
- **This computer** in the Remote tab: its graphics cards, its processor and
  thread count, and what it lends (its GPU, how many CPU threads).
- On a CPU backend, this computer's CPU searches beside the remote machines.

## 0.3.0

### New and improved

- **Approximate physics:** Search > Physics: Approximate searches on a fast
  approximation of the game's physics, many times more attempts a second, and
  rebuilds every new best on the exact physics before it counts. On CUDA, HIP
  and the multi-threaded CPU, for every target and condition.
- **Faster promoted approximate searches on the GPU:** a promotion no longer
  throws away the batch the GPU already computed: about 11% more attempts a
  second in a promoting search (RTX 5060, 0.90M to 1.01M), same results run
  to run.
- **In-game look:** Graphics > Render > In-game draws the race with the
  game's own textures, lighting and car, with ForeverTAS's targets and
  trajectories on top. File > Export to MP4 records the race that way.
- **New targets:** Distance to checkpoint/finish (straight, or around walls:
  it goes for the part of the trigger the car can reach), velocity towards a
  point, fastest entry into a box or shape, and pose targets with a weight per
  axis.
- **Gates target:** an ordered list of gates (position, heading, and limits
  across, up, on speed, heading and wheels on the ground): the car must cross
  each earlier one honestly and in order, and the search lowers the time it
  crosses the last. Misses can be ranked by how close they came, so a search
  climbs towards a gate nothing reaches yet. CPU backends with exact physics.
  See docs/GATES.md. (From a contribution by thirkle.)
- **Window chains:** link the time windows of passes and targets with a
  color; changing one moves the others, as in TICK.
- **Driving:** any driving key or the gamepad takes over the race that
  plays, from where it is. Each takeover is an attempt (Attempts panel) you
  can watch again or keep as the base inputs (Undo keep goes back). Pause,
  speed, rewind, single ticks and savestates (F1-F12, Shift to save) work
  while driving.
- **Game cameras:** keys 1, 2 and 3 are the car's camera slots as the game
  has them (behind, close, inside).
- **Edit > Preferences:** every race key and gamepad button can be changed;
  the gamepad's device and steering deadzone; MCP. The first launch picks the
  race keys for your keyboard layout (AZERTY too).
- **Go to:** type where to go and press Enter: a time (30, 1:02.35, 1500ms),
  from where you are (+2, -0.5), a checkpoint (cp 3, next, prev, finish), a
  share of the race (50%) or a tick (tick 120). In the Playback panel when it
  is wide enough, and from the race view with Ctrl+G. Bindable in Controls:
  Go to..., Go to again (the last place typed: type +5 once for a five-second
  skip key), Next checkpoint (Page Down) and Previous checkpoint (Page Up).
- **MCP (AI assistants):** Claude or any MCP client can drive ForeverTAS: load
  maps, test input scripts headlessly (single runs, batches, snapshots), set
  up and run searches and read the results, all visible in the window. Off
  until turned on in Edit > Preferences > MCP, which shows the client
  configuration to copy; with ForeverTAS closed, a client opens it. See
  docs/MCP.md. (From a contribution by thirkle.)
- **Base inputs:** TMInterface time ranges: `0.50-1.20 press up` presses at
  0.50 and releases at 1.20.
- **Inputs timeline:** across or down, with a cursor you drag (it keeps
  going past the window's edge, held like a game holds the pointer).
- **New look:** every panel is now a sheet of glass over the race view, which
  fills the whole window. Light and dark mode are gone; there is one look.
  View > Glass look... adjusts how dark, blurred and bent the glass is.
- **Panels you arrange yourself:** Inputs, Graphics, Bruteforce, Code, the race
  viewer header, Camera, Scripted telemetry, Splits, Playback, Manual driving,
  Whiteboard and Drawings are all panels. Drag a panel by its title to move it.
  While dragging, drop targets appear: drop on a panel's side to split its
  space, on its middle to stack the two as tabs, or on a window edge to dock
  along that edge. Drop anywhere else and the panel floats; floating panels
  stick to each other's edges and never leave the window. Drag the gaps between
  docked panels to resize them, or the edges of a floating panel.
- **Closable panels:** every panel has a close button and comes back in the same
  place from the View menu. Splits, Scripted telemetry and Manual driving still
  appear only when they have something to show.
- **Panel headers** can be hidden: click a panel's top edge, or View >
  Panel headers. Base, Target, Passes, Search and Results are panels of their
  own.
- **Menu bar:** File: Open map or replay (loads it right away), Extract
  inputs from replay, Export to MP4, Set packs folder. Edit: Undo, Redo, Cut,
  Copy, Paste, Select all, Preferences. View: the panels, Panel headers, Hide
  all panels (Tab), Show viewer, Full screen (F11), zoom (Ctrl++ / Ctrl+- /
  Ctrl+0), Glass look and Reset layout. Help: Check the car, Open log folder.
- The panel layout, zoom, glass look, window size and full screen are saved
  between sessions.
- **Faster GPU setup:** batch calibration takes under ten seconds and
  matches tuning by hand. Stop ends a search at once. History and Current best
  show every decimal.
- **One download per system:** a single ForeverTAS for Linux and one for
  Windows, for every GPU. ForeverTAS downloads the GPU support for your
  graphics card by itself (8 to 15 MB, checked before use), and again when you
  change cards. Earlier versions update into it as usual.
- **Two graphics cards at once:** with an NVIDIA and an AMD card, the backend
  list shows **GPU** with a box per card. Tick one or both: ticked cards search
  together, each its own attempts, and share their best runs. Each card keeps
  its own batch settings. ForeverTAS downloads the GPU support for both.
- **Logs:** each session writes a log, with a crash report if ForeverTAS
  crashes or freezes. Help > Open log folder; please send it with bug
  reports.

### Fixes

- **Plain error messages:** when a search can't start, the message says where
  (Search, Target, or Pass 2 with its kind) and what, in plain words; a setting
  that can't be read is named as the window shows it, with its value and what
  it takes ("Minimum steering insertions" can't be "3.5": it takes a whole
  number, 0 or more), instead of "input insertion settings are invalid".
- Editing the base inputs (typing, pasting, Copy current race, Keep) now
  shows the base inputs' run at the same moment, whatever you were watching:
  an attempt, the best, or a drive (which ends, its attempt kept). Before, the
  edit changed nothing on screen until you picked the run yourself.
- Number fields store what they show: a number typed out of a field's range
  or with decimals where whole numbers go was kept as typed (and refused by
  the search, "settings are invalid") while the field showed it corrected. A
  value saved that way now shows as it is stored.
- **The vanishing car:** a car (the best, a drive after a takeover, any
  car) could stop being drawn while everything else showed, until another
  run was chosen. Qt Quick 3D gives a car shape that comes back into the view
  (no car of that color was shown for a while: a search's best cleared, a
  drive ended) an empty copy and never fills it. ForeverTAS now fills it
  again. The same held for every 3D shape it draws (trajectories, targets).
- **Gamepad:** a connected gamepad now drives and can be bound straight away
  (Preferences > Gamepad, Device: Automatic, the first connected), where before
  nothing happened until one was picked by hand. The tab shows the last button
  pressed and names controllers seen without a gamepad layout; the log lists
  every controller and which one is in use. A chosen gamepad plugged into
  another port is found again.
- Pressing Enter in some settings froze or closed ForeverTAS.
- A hidden panel header could not be brought back.
- Box, pose and other gizmos could not be dragged in the race view; drags
  are lighter.
- Pose targets: copy the position and the rotation separately, from the
  camera or the car; copying the camera's rotation gave a flipped car.
- Scripted telemetry can be edited again (pencil button).
- `car.localvel` read 0 on every backend.
- Windows: GPU searches could crash when starting. AMD: an RX 7600 XT had
  every batch size refused; Linux AMD searches failed with "invalid argument".
- The best of an autorestart was shown in the next cycle; entry dot, camera
  buttons and long lists fixed; memory is given back after loading a map.

### Removed

- **CUDA fast mode** and the **Vulkan** physics backend. CUDA, HIP and the CPU
  backends remain. A search saved with Vulkan selected opens on Reference.

## 0.2.7

### Fixes

- Session rows show finish times in seconds under "Finish time", including
  previously saved sessions.
- Autorestart continues after cycles where no iteration meets the conditions.
  Stop and Abort still end the search; unsuccessful cycles do not save a fake result.
- Fixed CUDA/HIP Tree search and Adaptive escalation sometimes stopping with
  "sandbox input timeline is invalid" after finding improvements. Inputs just
  beyond the simulation horizon now stay in the correct order when the best
  result becomes the new baseline. CPU simulation and scoring are unchanged.

## 0.2.6

### Fixes

- Removed ForeverTAS's GPU step time limit. Long GPU steps no longer stop a search or prevent a batch from running just because they take too long, in both manual and calibrated searches. Memory checks and the Stop button still work. System and graphics-driver timeouts are unchanged.

## 0.2.5

### New and improved

- **Tree search (CPU):** a new search that improves your run with small, local changes. By default each attempt changes one of four segments of the mutation window and keeps the rest at the current best, and every CPU worker follows its own improvements for five seconds before adopting the shared best ("islands"). In our tests it beat basic bruteforce in 48 of 56 paired runs, and with islands it escaped a slower outcome every time where basic bruteforce never did. Change the segments per attempt, what the other segments do, and the island migration time in the search settings; advanced options cover leaves per tree and mixing in basic bruteforce workers.
- **Adaptive escalation (CPU):** a new search that starts with one changed segment per attempt and doubles the number of changed segments each time it stalls, returning to one after any improvement.
- **Tree search and adaptive escalation on CUDA/HIP:** each GPU candidate changes randomly selected segments and keeps the remaining controls at the current best. Adaptive escalation doubles the changed-segment count after stalled batches and resets it after an improvement. CPU prefix sharing, islands, and other CPU search behavior are unchanged.
- **More GPU targets:** custom polygon-prism volume entry targets now run on CUDA/HIP, and checkpoint time targets are enabled on HIP.
- **Faster finish and entry searches:** attempts that can no longer beat the current best finish or volume-entry time now stop early on CPU backends, with identical results.

## 0.2.4

Changes since **0.2.2**.

### New and improved

- **More ways to search on your GPU:** Vulkan and HIP join CUDA, with dedicated NVIDIA builds and AMD RX 7000/9000 packages.
- **Simpler installation and updates:** a Windows installer, in-app updates on Windows and Linux, automatic GPU-package recommendations, and package switching without losing settings.
- **Saved search sessions:** automatically restart after a duration or attempt count, save each cycle, and browse, sort, preview, or copy previous results. Best-run previews belong to the current session.
- **Custom objectives:** write expressions to minimize, maximize, or reach a chosen value; combine several goals in one search on CPU or GPU.
- **Reorganized search controls:** dedicated Base, Target, Passes, and Search tabs, visual target selection, and grouped controls for adding, reordering, and deleting input passes.
- **Edit time ranges in the 3D view:** drag input-pass and evaluation windows, the simulation horizon, and stunt deadlines directly along the trajectory. Capture the current timeline time into a field, or select the full run or the remaining run in one click.
- **Easier target placement:** pick a point directly in the scene or copy the car/camera position. Set velocity direction from the car's travel, heading, or an axis, with a visible direction arrow and alignment cone.
- **See what the search evaluates:** visual markers and live measurements for targets, entry/finish events, stunt scores, and satisfied conditions. Telemetry text now supports calculations and these evaluation fields.
- **Control the viewer's appearance:** a Runs/Overlays/Targets panel with visibility, colors, opacity, line widths, dashed lines, and draw-through options for individual items.
- **Undo and redo across the editor:** search settings, input passes, target edits, drawings, telemetry, and appearance changes, not just the base input script.

### Fixes from 0.2.2

- Corrected yaw, pitch, and roll in pose targets and condition scripts so they match the car's orientation in the viewer.
- Camera shortcuts **1, 2, 3, and 7** work after clicking the race preview, rather than requiring focus on the camera controls.
- Fixed CUDA compatibility on older NVIDIA GPUs. Regular CUDA supports compute capability 5.0+; unavailable Fast CUDA automatically falls back to regular CUDA.
- Loading maps and viewing trajectories no longer depend on the selected GPU search backend being available.
- Made CPU input-mutation sampling consistent between Windows and Linux for reproducible seeded searches.
