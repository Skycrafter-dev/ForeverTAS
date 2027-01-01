#ifndef FOREVERTAS_RENDER_MODULE_API_H
#define FOREVERTAS_RENDER_MODULE_API_H

/* Optional render modules for the ForeverTAS race view.
 *
 * A build may ship a shared library named forevertas-render-module next to
 * the executable. When it loads, the mode it offers joins the race view's
 * Render list: the module draws the loaded map, and the selected run's car,
 * from the race view's camera, in the same frame as the race view, and the
 * race view shows its other cars and overlays over it. It can also render a
 * run to a video file. Builds without the library simply do not offer the
 * mode.
 *
 * Version 2 modules draw into the race view's own OpenGL framebuffer
 * (ftrm_render). Version 3 modules draw on a graphics device of their own
 * and share the frames with the race view's OpenGL context without copies
 * (ftrm_share_frames, ftrm_draw_shared): images and semaphores the host
 * imports with GL_EXT_memory_object and GL_EXT_semaphore.
 *
 * Only C types cross this boundary, so the library may come from another
 * compiler.
 */

#ifdef __cplusplus
extern "C" {
#endif

#define FTRM_API_VERSION 4

typedef struct FtrmCamera {
    float position[3];
    float target[3];
    float up[3];
    float verticalFovDegrees;
    float nearClip;
    float farClip;
} FtrmCamera;

/* A control of the run, as TMUF records it: switches are 1 (pressed) or 0,
 * Steer and Gas are analog from -65536 to 65536. timeMs is race time, on
 * the 10 ms tick grid. */
enum {
    FTRM_ACCELERATE = 0,
    FTRM_BRAKE = 1,
    FTRM_STEER_LEFT = 2,
    FTRM_STEER_RIGHT = 3,
    FTRM_STEER = 4,
    FTRM_GAS = 5,
    FTRM_RESPAWN = 6,
    /* Keys that only the scripts of a TMUnlimiter map read. */
    FTRM_HORN = 7,
    FTRM_TMUNLIMITER_KEY1 = 8,
    FTRM_TMUNLIMITER_KEY2 = 9
};

typedef struct FtrmControl {
    int timeMs;
    int control;
    int value;
} FtrmControl;

typedef struct FtrmFrame {
    FtrmCamera camera;
    /* Race time shown, in milliseconds; fractions blend between ticks. */
    double raceTimeMs;
    /* Draw the run's car (game skin, shadow, effects). */
    int showCar;
    /* 0: from `camera`; 1 to 3: from TMUF's race camera of that key
     * instead, following the car as in the game. */
    int gameCamera;
} FtrmFrame;

/* The car of the last frame drawn, for the host's diagnostics (optional:
 * ftrm_car_state may be missing from older modules). */
typedef struct FtrmCarState {
    /* Race time the frame showed, and the module's race tick then. */
    double raceTimeMs;
    unsigned tick;
    /* Where the module's own simulation has the car at that tick. */
    float position[3];
    /* 1 when the frame was asked to draw the car (FtrmFrame::showCar). */
    int shown;
    /* Controls the module simulates; frames drawn so far. */
    int controlCount;
    unsigned framesDrawn;
} FtrmCarState;

typedef struct FtrmModule FtrmModule;

/* FTRM_API_VERSION the library was built against. */
typedef int (*FtrmApiVersionFunction)(void);
/* The mode's name in the Render list (UTF-8). */
typedef const char *(*FtrmModeLabelFunction)(void);

/* Opens the module for an installation's Packs directory; cacheDirectory
 * (may be empty) keeps work worth reusing between runs. No OpenGL; any
 * thread. Null on failure, with a message in error. */
typedef FtrmModule *(*FtrmCreateFunction)(const char *packsDirectory,
                                          const char *cacheDirectory,
                                          char *error, int errorSize);
/* Reads the map of a Challenge.Gbx or Replay.Gbx (UTF-8 path) and bakes
 * its lighting into the cache unless already there: the slow part of a
 * load. Any thread, but not while the module is used elsewhere. With
 * useCurrentContext, it bakes with the OpenGL 3.3+ context current on the
 * calling thread (a context of the host's other than the one it renders
 * with); otherwise with one of its own (version 3 modules ignore it and
 * upload the map too). Returns 1 on success. */
typedef int (*FtrmPrepareFunction)(FtrmModule *module, const char *mapPath,
                                   int useCurrentContext, char *error,
                                   int errorSize);

/* The world a map is built as. TMUnlimiter, a mod of the running game,
 * builds some maps otherwise than the game alone: a replay driven with it
 * needs its world. */
#define FTRM_WORLD_GAME 0
#define FTRM_WORLD_TMUNLIMITER 1
/* As version 1.3.0.2 of the mod, which turns blocks slightly otherwise. */
#define FTRM_WORLD_TMUNLIMITER_1302 2
/* As version 1.3 of the mod, which creates the blocks in the opposite order. */
#define FTRM_WORLD_TMUNLIMITER_13 3
/* As version 2.0 of the mod runs a map of an older version. */
#define FTRM_WORLD_TMUNLIMITER_20 4
/* As the game alone builds it, but in the size that the map says: the game
 * gives every map the size of its decoration and removes blocks outside. */
#define FTRM_WORLD_MAP_SIZE 5
/* Optional on API 4 (ftrm_set_map_world): the world of the maps prepared
 * from now on; the game's until told otherwise. Call it before ftrm_prepare,
 * on its thread. Returns 1 on success, 0 for a world the module lacks. A
 * module without this function only builds the game's world: the host must
 * not draw a TMUnlimiter map with it. */
typedef int (*FtrmSetMapWorldFunction)(FtrmModule *module, int world);

/* When the frames of the run shown on a TMUnlimiter map were drawn: the mod
 * runs the map's clips and moves its blocks once per frame, on a clock that a
 * replay does not store. ForeverValidator finds it from the replay's ghost. */
typedef struct FtrmRecordedFrames {
    /* What the race's clock showed when the race started, if clockKnown; else
     * as long as the countdown takes. */
    int clockKnown;
    unsigned clockAtStartMs;
    /* For each clip the car started, how many ticks later it began. */
    const unsigned char *clipStartDelays;
    int clipStartDelayCount;
    /* Race times (ms) of the ticks, in order, that were not their frame's
     * last. */
    const int *ticksWithoutFrame;
    int tickWithoutFrameCount;
    /* Race times (ms) of the ticks, in order, after which more than one frame
     * was drawn: an entry for each further one. */
    const int *ticksWithMoreFrames;
    int tickWithMoreFramesCount;
    /* 1: driven with version 2.0.0 or 2.0.1 of the mod, which took the car's
     * body for one on the ground whenever it was worked out again. */
    int bodyAsOnGround;
    /* The random numbers that the map's scripts got, as far as the recording
     * tells them. */
    const unsigned short *scriptDraws;
    int scriptDrawCount;
    /* The memory that the try before left to the map's scripts; none when
     * they have the values from the map's loading. */
    const unsigned *scriptStart;
    int scriptStartCount;
    /* The start line that the car starts from. */
    unsigned startLine;
    /* The keys for the map's scripts that the player used before the race
     * started, three numbers each: the race time (ms, below 0), the key (0 the
     * horn, 1 and 2 TMUnlimiter's), and 1 for pressed or 0 for released. */
    const int *countdownKeys;
    int countdownKeyCount;
    /* How long the race's countdown took (ms); 0: as long as usual. */
    unsigned countdownMs;
} FtrmRecordedFrames;
/* Optional on API 4 (ftrm_set_recorded_frames): the frames of the runs shown
 * on the maps prepared from now on (null: none are known). Call it before
 * ftrm_prepare, on its thread. */
typedef void (*FtrmSetRecordedFramesFunction)(FtrmModule *module, const FtrmRecordedFrames *frames);

/* The calls below need the host's OpenGL 3.3+ context current, the same
 * one each time, on the thread that owns it. */

/* Uploads the prepared map and bakes its lighting unless cached. */
typedef int (*FtrmUploadFunction)(FtrmModule *module, char *error,
                                  int errorSize);
/* The run whose car is drawn. */
typedef void (*FtrmSetControlsFunction)(FtrmModule *module,
                                        const FtrmControl *controls,
                                        int count);
/* Optional API 4 extension. Call on the same thread as the draws, after
 * upload. Shows the track's wire (ftrm_set_track_wire) over the textured
 * frame. */
typedef void (*FtrmSetTrackWireframeFunction)(FtrmModule *module, int enabled);
/* A part of the track's wire: lines in the colours of their points, in the
 * world, hidden behind the scene. */
typedef struct FtrmWirePart {
    /* 0: stays where it is; 1 + a moving block's index among the map's
     * motions (ForeverValidator's numbering): moves with that block */
    unsigned int motion;
    const float *points; /* x, y, z, r, g, b, a each */
    int pointCount;
    const unsigned int *lines; /* two indices a line */
    int indexCount;
} FtrmWirePart;
/* Optional API 4 extension, with ftrm_set_track_wireframe. Call on the same
 * thread as the draws, after upload. The wire the map shows with it
 * (ForeverTAS: the Wireframe view's); count 0 removes it. Returns 1 on
 * success. */
typedef int (*FtrmSetTrackWireFunction)(FtrmModule *module, const FtrmWirePart *parts, int count);
/* Draws a frame into framebuffer (of width x height pixels, with depth),
 * leaving OpenGL state modified. Returns 1 on success. */
typedef int (*FtrmRenderFunction)(FtrmModule *module, const FtrmFrame *frame,
                                  unsigned framebuffer, int width, int height,
                                  char *error, int errorSize);
/* Deletes the module's OpenGL objects. */
typedef void (*FtrmReleaseFunction)(FtrmModule *module);
/* The last frame's car (FtrmCarState); 0 before the first frame. Call it
 * where ftrm_render is called (the same thread and context). */
typedef int (*FtrmCarStateFunction)(FtrmModule *module, FtrmCarState *state);

/* Version 3: frames shared with the host's OpenGL context.
 *
 * The module draws on its own device; ftrm_prepare then also uploads the
 * map (any thread), and ftrm_upload, ftrm_share_frames, ftrm_draw_shared,
 * ftrm_frame_released and ftrm_release need no OpenGL context but must be
 * called on one thread, not overlapping each other.
 *
 * The images: a few of them, RGBA8 (GL_RGBA8), rows bottom-up as OpenGL's
 * textures, each on its own (dedicated) memory. Each has two semaphores:
 * `ready`, which the module signals once a frame is drawn into the image,
 * and `released`, which the host signals when it no longer reads it. The
 * images are in GL_LAYOUT_SHADER_READ_ONLY_EXT for the host on both.
 *
 *   ftrm_share_frames(module, width, height, &frames)  once, and on resize
 *   host: import every image and semaphore
 *   each frame:
 *     ftrm_draw_shared(module, &frame, &slot)
 *     host: glWaitSemaphoreEXT(ready[slot]), read the image,
 *           glSignalSemaphoreEXT(released[slot]), glFlush,
 *           ftrm_frame_released(module, slot)
 */

#define FTRM_MAX_SHARED_FRAMES 4

/* How the handles are passed: POSIX file descriptors
 * (GL_HANDLE_TYPE_OPAQUE_FD_EXT), or Windows NT handles
 * (GL_HANDLE_TYPE_OPAQUE_WIN32_EXT). */
enum { FTRM_HANDLE_OPAQUE_FD = 1, FTRM_HANDLE_OPAQUE_WIN32 = 2, FTRM_HANDLE_OPAQUE_WIN32_KMT = 5 };

typedef struct FtrmSharedFrames {
    int count;
    int width;
    int height;
    int handleType;
    /* The size each image's memory import takes. */
    unsigned long long memorySize;
    /* New handles that the host owns: an fd passes to OpenGL with its
     * import, an NT handle the host closes after importing it. A value
     * holds an int fd or a HANDLE. */
    long long memory[FTRM_MAX_SHARED_FRAMES];
    long long ready[FTRM_MAX_SHARED_FRAMES];
    long long released[FTRM_MAX_SHARED_FRAMES];
} FtrmSharedFrames;

/* Some OpenGL drivers only share semaphores with contexts created while a
 * Vulkan device exists in the process. A host calls this once, before it
 * creates the OpenGL context it shows frames in, with that GPU's
 * GL_DEVICE_UUID_EXT and GL_DRIVER_UUID_EXT (read from a context of its
 * own made earlier), or with zeros for the module's pick. The module then
 * keeps a device of that GPU open for the rest of the run, and draws on
 * that GPU unless ftrm_select_device says otherwise. Returns 1 when it
 * has the device. Optional: older version 3 modules lack it. */
typedef int (*FtrmOpenDeviceFunction)(const unsigned char deviceUuid[16],
                                      const unsigned char driverUuid[16]);

/* Optional: which GPU's frames the host's OpenGL really reads. A PC with
 * several GPUs can import a frame from one GPU into OpenGL on another with
 * no error, reading nothing; so a host checks before choosing: on each GPU
 * (numbered 1..ftrm_gpu_count()) one frame filled with a known colour,
 * imported as a shared frame (frame->count 1, its ready semaphore
 * signalled once filled; the handles are the host's), read back, and
 * freed with ftrm_share_test_end. ftrm_use_gpu then keeps the GPU that
 * passed for the run, in place of ftrm_open_device's match: every module
 * draws on it, and ftrm_select_device is not needed. */
typedef struct FtrmGpuInfo {
    char name[256];
    unsigned char deviceUuid[16];
    unsigned char driverUuid[16];
    unsigned char luid[8];
    int luidValid;
    unsigned nodeMask;
    /* 1: a CPU implementation */
    int software;
} FtrmGpuInfo;
typedef struct FtrmShareTest FtrmShareTest;
typedef int (*FtrmGpuCountFunction)(void);
typedef int (*FtrmGpuInfoFunction)(int gpu, FtrmGpuInfo *info);
/* handleType: FTRM_HANDLE_*, 0 for the platform's (some NVIDIA drivers'
 * OpenGL on Windows imports only FTRM_HANDLE_OPAQUE_WIN32_KMT). */
typedef FtrmShareTest *(*FtrmShareTestFunction)(int gpu, int width, int height,
                                                const unsigned char rgba[4],
                                                int handleType,
                                                FtrmSharedFrames *frame,
                                                char *error, int errorSize);
typedef void (*FtrmShareTestEndFunction)(FtrmShareTest *test);
/* ... and frames are then shared with that handle type. */
typedef int (*FtrmUseGpuFunction)(int gpu, int handleType);

/* Picks the device the host's OpenGL context runs on, by its
 * GL_DEVICE_UUID_EXT and GL_DRIVER_UUID_EXT: frames only share between
 * the same device and driver. Call before ftrm_prepare. Returns 1 when the
 * module has that device. */
typedef int (*FtrmSelectDeviceFunction)(FtrmModule *module,
                                        const unsigned char deviceUuid[16],
                                        const unsigned char driverUuid[16]);
/* Makes the images frames are drawn into at this size, in place of earlier
 * ones (the host must have released those and stopped using them). count
 * from 2 to FTRM_MAX_SHARED_FRAMES. Returns 1 on success. */
typedef int (*FtrmShareFramesFunction)(FtrmModule *module, int width,
                                       int height, int count,
                                       FtrmSharedFrames *frames, char *error,
                                       int errorSize);
/* Draws a frame into the next image the host released; *slot says which.
 * Returns 1 on success, 0 on failure, and FTRM_DRAW_FRAMES_REPLACED when
 * the module's GPU device was lost and made again (the map loaded again):
 * nothing was drawn, and the shared frames are gone; the host deletes what
 * it imported, calls ftrm_share_frames again and draws again. */
#define FTRM_DRAW_FRAMES_REPLACED 2
typedef int (*FtrmDrawSharedFunction)(FtrmModule *module,
                                      const FtrmFrame *frame, int *slot,
                                      char *error, int errorSize);
/* The host signalled the slot's `released` semaphore and flushed. */
typedef void (*FtrmFrameReleasedFunction)(FtrmModule *module, int slot);

/* Optional (modules of version 3 may lack it): draws the frame on the
 * module's own device and copies it to `rgba` (top-down rows of opaque
 * RGBA8, `rowBytes` apart), for hosts that cannot import shared frames (no
 * OpenGL on the module's device) and for small views. Needs a prepared
 * map (ftrm_open_device is not needed). Returns 1 on success, 0 on
 * failure (*error), FTRM_DRAW_FRAMES_REPLACED after the module made its
 * device again (call again). */
typedef int (*FtrmDrawPixelsFunction)(FtrmModule *module, const FtrmFrame *frame,
                                      int width, int height, unsigned char *rgba,
                                      int rowBytes, char *error, int errorSize);

/* A note for the user about how the prepared map is drawn, or null: e.g.
 * that no usable GPU was found and the CPU draws (slowly). Optional. */
typedef const char *(*FtrmDeviceNoticeFunction)(FtrmModule *module);

/* Optional (Simplified view): the map as plain coloured triangles, three
 * vertices a triangle, each with its face's normal and its material's
 * colour (its main texture's average; alpha is the texture's coverage of
 * see-through materials). Loaded on the CPU alone, no GPU or OpenGL, on any
 * thread: ftrm_flat_map_create with the Packs folder and the map (a
 * Challenge.Gbx, or a replay and its map). Null on failure (*error). The
 * meshes stay valid until ftrm_flat_map_destroy. */
typedef struct FtrmFlatVertex {
    float position[3];
    float normal[3];
    unsigned char color[4];
} FtrmFlatVertex;

/* A mesh's colours are see-through: draw it blended, after the others. */
#define FTRM_FLAT_TRANSLUCENT 1
/* Both sides of its triangles show; otherwise only the side its normals
 * point to (counter-clockwise seen from there), as the game culls. */
#define FTRM_FLAT_DOUBLE_SIDED 2
/* Optional: vertices are in the selected car's chassis-local frame. */
#define FTRM_FLAT_VEHICLE 4

typedef struct FtrmFlatMap FtrmFlatMap;
typedef FtrmFlatMap *(*FtrmFlatMapCreateFunction)(const char *packsDirectory, const char *mapPath,
                                                  char *error, int errorSize);
/* Optional entry point; the existing creator never emits vehicle batches. */
typedef FtrmFlatMapCreateFunction FtrmFlatMapCreateWithVehicleFunction;
/* Optional on API 4 (ftrm_flat_map_create_in_world): the same with the
 * FTRM_WORLD_* the map is built as, and the vehicle when withVehicle is set.
 * Null for a world the module lacks. */
typedef FtrmFlatMap *(*FtrmFlatMapCreateInWorldFunction)(const char *packsDirectory, const char *mapPath,
                                                         int world, int withVehicle, char *error, int errorSize);
typedef int (*FtrmFlatMapMeshCountFunction)(const FtrmFlatMap *map);
/* Returns 1 with the mesh's vertices, their count and its FTRM_FLAT_*
 * flags, 0 for no such mesh. */
typedef int (*FtrmFlatMapMeshFunction)(const FtrmFlatMap *map, int index, const FtrmFlatVertex **vertices,
                                       int *vertexCount, int *flags);
/* Optional on API 4 (ftrm_flat_map_mesh_motion): 0 for a mesh that stays where
 * its vertices are, else the number of the motion that moves it. */
typedef int (*FtrmFlatMapMeshMotionFunction)(const FtrmFlatMap *map, int index);
/* Optional on API 4 (ftrm_flat_map_motion): where a motion has taken its
 * meshes at a race time: the columns x, y, z of the rotation, then the
 * translation. frames may be null. Returns 0 for no such motion. */
typedef int (*FtrmFlatMapMotionFunction)(const FtrmFlatMap *map, int motion, int raceTimeMs,
                                         const FtrmRecordedFrames *frames, float transform[12]);
typedef void (*FtrmFlatMapDestroyFunction)(FtrmFlatMap *map);

/* No OpenGL; frees the module. */
typedef void (*FtrmDestroyFunction)(FtrmModule *module);

/* ftrm_allow_float64: whether modules created from now on may compute in
 * 64-bit floats on the graphics card where it supports them (the default).
 * Some drivers' shader compilers crash on such code; with 0, those values
 * are computed on the CPU instead (the same pictures). */
typedef void (*FtrmAllowFloat64Function)(int allowed);

/* Renders a run to an MP4 file as TMUF shows a replay: countdown, race
 * camera, HUD and the game's car. Any thread; blocks until done. Version 2
 * modules draw with the context current on the calling thread when
 * useCurrentContext is set (as for FtrmPrepareFunction), otherwise with one
 * of their own; version 3 modules always use their own device. progress
 * (may be null) gets the frames done so far;
 * a non-zero *cancel stops it. Returns 1 when the file is complete. */
typedef struct FtrmVideoSettings {
    const char *packsDirectory;
    /* As for FtrmCreateFunction; may be empty. */
    const char *cacheDirectory;
    const char *mapPath;
    const char *outputPath;
    const FtrmControl *controls;
    int controlCount;
    /* Race time to stop at, in milliseconds. */
    int durationMs;
    /* TMUF's race camera: 1, 2 or 3. */
    int camera;
    int width;
    int height;
    int framesPerSecond;
    /* Video bit rate in kilobits per second (H.264 only); 0: constant
     * quality, the codec's own good setting. */
    int bitrateKbps;
    int useCurrentContext;
    /* FTRM_VIDEO_AV1 (smallest files for the quality) or FTRM_VIDEO_H264
     * (plays on every device). */
    int codec;
} FtrmVideoSettings;

#define FTRM_VIDEO_AV1 0
#define FTRM_VIDEO_H264 1

typedef void (*FtrmVideoProgress)(void *user, int framesDone, int frameCount);
typedef int (*FtrmExportVideoFunction)(const FtrmVideoSettings *settings,
                                       FtrmVideoProgress progress, void *user,
                                       const volatile int *cancel,
                                       char *error, int errorSize);
/* Optional on API 4 (ftrm_export_video_in_world): the same, with the
 * FTRM_WORLD_* the map is built as. */
typedef int (*FtrmExportVideoInWorldFunction)(const FtrmVideoSettings *settings, int world,
                                              FtrmVideoProgress progress, void *user,
                                              const volatile int *cancel,
                                              char *error, int errorSize);

/* Optional on API 4 (ftrm_export_video_with_frames): the same, with when the
 * run's frames were drawn (null: not known). */
typedef int (*FtrmExportVideoWithFramesFunction)(const FtrmVideoSettings *settings, int world,
                                                 const FtrmRecordedFrames *frames,
                                                 FtrmVideoProgress progress, void *user,
                                                 const volatile int *cancel,
                                                 char *error, int errorSize);

/* --- Version 4: the host's window draws on the module's own device -------
 *
 * No frames cross between graphics APIs. The host makes a VkInstance with
 * the extensions ftrm_vulkan_instance_extensions lists (and its own window
 * system's), ftrm_vulkan_open makes the module's device on it, and the
 * host's window draws with that same device and queue. Each module draws
 * into an image of that device (ftrm_frame_image) that the host samples
 * like any texture of its own. Optional: hosts check for the symbols. */

/* The instance extensions the module's device needs (names valid for the
 * run) and the Vulkan version to make the instance for. 0 when this
 * computer's Vulkan cannot run the module. */
typedef int (*FtrmVulkanInstanceExtensionsFunction)(const char *const **names, int *count,
                                                    unsigned int *apiVersion);

typedef struct FtrmVulkanDevice {
    void *physicalDevice; /* VkPhysicalDevice */
    void *device;         /* VkDevice */
    unsigned int queueFamily;
    unsigned int queueIndex;
    char name[256];
} FtrmVulkanDevice;

/* Makes the device every module draws on for the rest of the run, on the
 * host's VkInstance (made for apiVersion), with the host's own device
 * extensions too (a window's swapchain). The GPU: a discrete one first,
 * else an integrated one. Its queue serves the host and the module: the
 * host submits on it only while it holds ftrm_vulkan_lock_queue (the lock
 * is recursive). Not while it calls ftrm_draw_image: the module's own
 * threads submit parts of a frame during the draw, and the draw waits for
 * them. Returns 1 with *device filled; 0 with *error. */
typedef int (*FtrmVulkanOpenFunction)(void *instance, unsigned int apiVersion,
                                      const char *const *deviceExtensions, int deviceExtensionCount,
                                      FtrmVulkanDevice *device, char *error, int errorSize);
typedef void (*FtrmVulkanLockQueueFunction)(void);
typedef void (*FtrmVulkanUnlockQueueFunction)(void);

/* After the device was lost (the GPU stopped and was reset): a new device on
 * the same GPU, made as ftrm_vulkan_open made the first, for the host's
 * window and every module made from now on. Modules and images made before
 * keep the lost one and let go of their part of it when destroyed; it is
 * never destroyed itself. Call it with no host frame in flight on the old
 * device. Returns 1 with *device filled; 0 with *error (the GPU not back
 * yet: try again a little later). Optional: hosts check for the symbol. */
typedef int (*FtrmVulkanReopenFunction)(FtrmVulkanDevice *device, char *error, int errorSize);

/* A frame image on the module's device: VK_FORMAT_R8G8B8A8_UNORM, sampled
 * by the host, in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL after each
 * ftrm_draw_image into it. *image gets the VkImage. Any module may draw into
 * it. Destroying it waits for the GPU (taking the queue lock); the host
 * destroys an image only once its own frames no longer use it. */
typedef struct FtrmImage FtrmImage;
typedef FtrmImage *(*FtrmImageCreateFunction)(int width, int height, unsigned long long *image,
                                              char *error, int errorSize);
typedef void (*FtrmImageDestroyFunction)(FtrmImage *image);

/* Draws a frame into the image and submits it on the queue, before the
 * host's own use of the image in its next submission on the same queue
 * (its barriers order the host's earlier reads and later ones). Call it
 * without the queue lock, on any thread (a first frame that makes the map's
 * pipelines, drawn on a loading thread, too): the module takes the lock
 * only for its own uses of the queue, so the host's frames go on while it
 * compiles. A module and an image are used by one thread at a time.
 * Returns 1, 0 on failure (*error), or FTRM_DRAW_FRAMES_REPLACED after the
 * device was lost and the map made again (draw again). */
typedef int (*FtrmDrawImageFunction)(FtrmModule *module, FtrmImage *image, const FtrmFrame *frame,
                                     char *error, int errorSize);

#ifdef __cplusplus
}
#endif

#endif
