#ifndef FOREVERTAS_VIEWER_RENDER_MODULE_LIBRARY_H
#define FOREVERTAS_VIEWER_RENDER_MODULE_LIBRARY_H

#include "viewer/render_module_api.h"

#include <QString>

#include <memory>
#include <vector>

#include <forevervalidator/experimental/physics_sandbox.h>

class QOffscreenSurface;
class QOpenGLContext;

namespace forevertas::viewer {

// The optional render module (render_module_api.h), loaded once: next to
// the executable, in the library folder beside it (AppImage), or where
// FOREVERTAS_RENDER_MODULE points.
struct RenderModuleLibrary {
    bool loaded = false;
    QString label;
    // FTRM_API_VERSION of the module: 2 draws into the window's OpenGL
    // framebuffer (render), 3 shares frames drawn on its own device.
    int version = 0;
    FtrmCreateFunction create = nullptr;
    FtrmPrepareFunction prepare = nullptr;
    FtrmUploadFunction upload = nullptr;
    FtrmSetControlsFunction setControls = nullptr;
    FtrmRenderFunction render = nullptr;
    FtrmReleaseFunction release = nullptr;
    FtrmDestroyFunction destroy = nullptr;
    // Null when the module cannot export video.
    FtrmExportVideoFunction exportVideo = nullptr;
    // Null for modules older than the car diagnostics.
    FtrmCarStateFunction carState = nullptr;
    // Version 3.
    FtrmOpenDeviceFunction openDevice = nullptr;
    FtrmSelectDeviceFunction selectDevice = nullptr;
    FtrmShareFramesFunction shareFrames = nullptr;
    FtrmDrawSharedFunction drawShared = nullptr;
    FtrmFrameReleasedFunction frameReleased = nullptr;
    // Optional: how the prepared map is drawn, for the user.
    FtrmDeviceNoticeFunction deviceNotice = nullptr;
    // Optional: frames drawn on the module's device and copied to memory,
    // for windows that do not draw with OpenGL.
    FtrmDrawPixelsFunction drawPixels = nullptr;

    bool sharesFrames() const { return version >= 3; }
};

const RenderModuleLibrary &LoadedRenderModule();

// Whether this computer offers OpenGL 3.3 or newer, which the module draws
// with, or, for a module that shares its frames, OpenGL with
// GL_EXT_memory_object and GL_EXT_semaphore to import them; such a module
// then opens its device. Needs the application object; call it before the
// window's OpenGL context exists (some drivers share semaphores only with
// contexts made after the module's device).
bool RenderModuleOpenGlUsable();

// The device OpenGL draws on here (GL_DEVICE_UUID_EXT, GL_DRIVER_UUID_EXT),
// as RenderModuleOpenGlUsable read it, for a module that shares frames to
// pick the same one; valid is false when unknown.
struct RenderModuleOpenGlDevice {
    bool valid = false;
    unsigned char device[16] = {};
    unsigned char driver[16] = {};
};
const RenderModuleOpenGlDevice &RenderModuleOpenGlDeviceIds();

// Where the module keeps work worth reusing between runs.
QString RenderModuleCacheDirectory();

// A run's controls as the module takes them.
std::vector<FtrmControl> RenderModuleControls(
        const std::vector<forevervalidator::experimental::PhysicsSandboxInputEvent>
                &events);

// An OpenGL context of ForeverTAS's own for a worker thread, which the
// module bakes and exports with: one the module made itself could clash
// with the window's (two OpenGL drivers in one process). Created and
// destroyed on the GUI thread; used on one worker thread.
class RenderModuleWorkerContext {
public:
    RenderModuleWorkerContext();
    ~RenderModuleWorkerContext();
    RenderModuleWorkerContext(const RenderModuleWorkerContext &) = delete;
    RenderModuleWorkerContext &operator=(const RenderModuleWorkerContext &) = delete;

    // On the worker thread: a context current there, or false.
    bool makeCurrent();
    // On the worker thread, when done with it.
    void release();

private:
    std::unique_ptr<QOffscreenSurface> surface_;
    std::unique_ptr<QOpenGLContext> context_;
};

}  // namespace forevertas::viewer

#endif
