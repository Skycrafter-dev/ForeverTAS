# Map renderer

The race view draws the map one of several ways (Graphics > Render). Runs,
trajectories, targets, drawings and the camera are the same in all of them.

## Render modes

- **In-game**: the render module (`src/render_module`, in downloads and
  source builds unless turned off) draws the map as the game does, on a
  graphics card with Vulkan 1.2. The window draws with Vulkan on the
  module's own device: the module draws each frame into an image of that
  device, which the window samples like any texture of its own, with no copy
  and nothing passed between graphics APIs (see
  `src/viewer/render_module_view.*` and
  `src/viewer/render_module_library.*`). The car of the selected run is the
  game's own unless Graphics > Game car for the selected run is off.
- **Simplified**: the render module's flat map (`src/viewer/flat_map.*`): one
  mesh per material kind, each triangle in the colour of the texels its UVs
  cover, unlit. It loads in about a second and draws on any computer.
- **Neutral**, **Collision**, **Wireframe** and **High Contrast**: the map's
  collision geometry, from the simulation itself (grey, coloured by surface,
  as lines, or with contrasting colours).

In-game and Simplified come only with builds that ship the render module, and
In-game only where the module's Vulkan device starts; the view starts in
In-game, else Simplified, else Neutral, and remembers the mode chosen last
while this computer offers it.

## In-game and the 3D view

ForeverTAS's own Qt Quick 3D view draws over In-game's frame: cars,
trajectories, targets, markers. So that the map hides what is behind it, the
flat map's meshes are drawn in that view with In-game's frame as their
material (`shaders/module_screen.frag`), each pixel the frame's own: they add
depth, not colour. The module's frames keep OpenGL's row order (bottom-up);
the window and that shader turn them the right way up. Until In-game's first frame, the flat map shows in its own
colours.

Layers drawn through blocks (X-ray) go into a second view over the first,
without depth from the map.

## Trajectory trail

**Graphics > Overlays > Trajectory trail** shows only the chosen number of
seconds leading up to the playhead. A value of **0** (the default) shows the
whole path. It applies to visible run trajectories, sample attempts and
improvement paths, including layers drawn through blocks. It changes only
what is drawn, not the run, search or scoring.

Trajectory vertices carry their replay timestamps. When the trail is active,
the material clips the interpolated time range. Scrubbing or playing moves
the bounds without rebuilding the path meshes.

## Maps kept loaded

In-game and Simplified follow the map, not its file: another replay of the same
map, or a tab on a map still open, loads nothing. The maps of the open tabs
stay loaded (`keptMapKeys`); others are released.

## Camera range

Camera near and far planes are recalculated from the camera's position, its
orbit distance and the map's collision bounds
(`src/viewer/camera_clip_planes.*`). The near plane follows the far plane to
keep a useful depth ratio.

## Verification

The viewer tests load a native replay and check every render mode, the flat
map's meshes, the In-game frame sharing (where a render module is present),
clip-plane calculation and repeated reloads.
