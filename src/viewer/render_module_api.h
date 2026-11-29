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

#define FTRM_API_VERSION 3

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
    FTRM_RESPAWN = 6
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

/* The calls below need the host's OpenGL 3.3+ context current, the same
 * one each time, on the thread that owns it. */

/* Uploads the prepared map and bakes its lighting unless cached. */
typedef int (*FtrmUploadFunction)(FtrmModule *module, char *error,
                                  int errorSize);
/* The run whose car is drawn. */
typedef void (*FtrmSetControlsFunction)(FtrmModule *module,
                                        const FtrmControl *controls,
                                        int count);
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
enum { FTRM_HANDLE_OPAQUE_FD = 1, FTRM_HANDLE_OPAQUE_WIN32 = 2 };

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

/* No OpenGL; frees the module. */
typedef void (*FtrmDestroyFunction)(FtrmModule *module);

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
    /* Video bit rate in kilobits per second; 0 picks one for the size. */
    int bitrateKbps;
    int useCurrentContext;
} FtrmVideoSettings;

typedef void (*FtrmVideoProgress)(void *user, int framesDone, int frameCount);
typedef int (*FtrmExportVideoFunction)(const FtrmVideoSettings *settings,
                                       FtrmVideoProgress progress, void *user,
                                       const volatile int *cancel,
                                       char *error, int errorSize);

#ifdef __cplusplus
}
#endif

#endif
