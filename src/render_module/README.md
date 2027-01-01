# In-game render module

ForeverTAS's "In-game" render mode: a shared library with a C interface
(`src/viewer/render_module_api.h`) beside the executable, loaded by
`src/viewer/render_module_library.cpp`. A crash in the renderer stays in its
own code, and the app runs without it (no In-game mode).

It draws with [ForeverViewer](https://github.com/Skycrafter-dev/ForeverViewer)'s
public C interface: `render.h` (a context on a Vulkan device, a frame target)
and `render_race.h` (the race, simulated from the selected run's controls and
drawn as the game shows it: its car and effects, no HUD, ForeverTAS's camera).
ForeverTAS's window draws on the module's own Vulkan device (API version 4:
`ftrm_vulkan_open`) and samples each frame from an image of that device
(`ftrm_draw_image`), with no copy and nothing passed between graphics APIs.
The older OpenGL host (version 3: images and semaphores exported to
GL_EXT_memory_object and GL_EXT_semaphore, on the device
`ftrm_select_device` picks by GL_DEVICE_UUID_EXT / GL_DRIVER_UUID_EXT) is
what the probe below uses.

The car's skin (optional calls): `ftrm_set_vehicle_skin` takes a skin zip
by game path or on disk (kept for maps prepared later);
`ftrm_profile_vehicle_skin` gives the player's profile choice and
`ftrm_vehicle_skins` the installed skins of a car, once a map is prepared.
Without a skin the car shows its own material.

Video export encodes with SVT-AV1 (AV1) or OpenH264 (H.264), muxed with
minimp4.

## Building

`CMakeLists.txt` here is a project of its own: it builds ForeverViewer's race
library from ForeverViewer's source (`FOREVERVIEWER_SOURCE_DIR`, at the commit
`cmake/RenderModule.cmake` pins) and the module on it. ForeverViewer carries
its own copy of ForeverValidator, whose targets share the app's names, so it
is not part of the app's CMake project.

`build-module.sh linux|windows` builds the module's dependencies and the
module, and stages it with its libraries and licenses in `$OUT/<system>`.
ForeverTAS's build runs it (`cmake/RenderModule.cmake`, with
`--system-libraries`) and installs the result beside the app; releases run it
in their own images (`packaging/release/release.py`). On Windows it runs in
MSYS2's MinGW-w64 shell, where it also builds ForeverViewer's shader compiler
(vkd3d-shader) itself, from the sources, patch and options ForeverViewer
names, as ForeverViewer's CMake build cannot run its Autotools configure
there (`FOREVERVIEWER_VKD3D_PREBUILT`).

`forevertas-render-module-probe` loads the module as ForeverTAS does:
`frame` draws frames into a headless OpenGL 4.5 host (EGL) and writes the
last one as the host sees it; `video` exports a video.
`forevertas-video-writer-check` checks the encoders on synthetic frames.
Neither ships.
