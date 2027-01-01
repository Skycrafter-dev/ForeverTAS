// Loads forevertas-render-module the way ForeverTAS does and checks it.
//
//   forevertas-render-module-probe <module> <packs> <map> frame <out.ppm>
//       [raceTimeMs width height frames]
// draws frames as the race view would, on a headless OpenGL 4.5 context
// (EGL, Linux) that imports the module's shared frames, and writes the last
// one as the host sees it (top row first).
//   forevertas-render-module-probe <module> <packs> <map> video <out.mp4>
//       [durationMs camera width height fps]
// exports a video of the run accelerating from the start.
//
//   forevertas-render-module-probe <module> <packs> <map> flat-car require-car
// checks the CPU-only car export and byte equality of the older flat map.
// "allow-fallback" also accepts a map whose installation has no car.
//
// The cache directory is $FTRM_PROBE_CACHE, or ftrm-cache.

#include "render_module_api.h"
#include "render_module_skin.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif
#if defined(__linux__)
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>
#include <thread>
#include <vector>

namespace {

// FTRM_PROBE_CAMERA=ex,ey,ez,tx,ty,tz,fov[,ux,uy,uz]: a fixed camera
// (vertical field of view in degrees); FTRM_PROBE_CLIP=near,far: its clip
// distances (ForeverTAS fits them to the map).
void ApplyProbeCamera(FtrmCamera *camera) {
    if (const char *fixed = std::getenv("FTRM_PROBE_CAMERA")) {
        float v[10] = {0, 0, 0, 0, 0, 1, 60, 0, 1, 0};
        std::sscanf(fixed, "%f,%f,%f,%f,%f,%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
                    &v[7], &v[8], &v[9]);
        *camera = {{v[0], v[1], v[2]}, {v[3], v[4], v[5]}, {v[7], v[8], v[9]}, v[6], 0.2f, 50000.0f};
    }
    if (const char *clip = std::getenv("FTRM_PROBE_CLIP")) {
        std::sscanf(clip, "%f,%f", &camera->nearClip, &camera->farClip);
    }
}

// Hosts draw the frame as it is: a pixel not fully opaque lets their own
// background through.
void PrintOpacity(const std::vector<unsigned char> &rgba) {
    std::size_t translucent = 0u, sum = 0u;
    unsigned lowest = 255u;
    for (std::size_t pixel = 0; pixel < rgba.size() / 4; ++pixel) {
        const unsigned alpha = rgba[pixel * 4 + 3];
        translucent += alpha != 255u;
        sum += alpha;
        lowest = alpha < lowest ? alpha : lowest;
    }
    std::printf("pixels not opaque: %zu of %zu (alpha lowest %u, mean %.1f)\n", translucent, rgba.size() / 4, lowest,
                rgba.empty() ? 0.0 : static_cast<double>(sum) / static_cast<double>(rgba.size() / 4));
}


#if defined(_WIN32)
using Library = HMODULE;
void *Symbol(Library library, const char *name) {
    return reinterpret_cast<void *>(GetProcAddress(library, name));
}
#else
using Library = void *;
void *Symbol(Library library, const char *name) { return dlsym(library, name); }
#endif

double Ms(std::chrono::steady_clock::time_point from) {
    return std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now() - from)
            .count();
}

const char *CacheDirectory() {
    const char *cache = std::getenv("FTRM_PROBE_CACHE");
    return cache != nullptr ? cache : "ftrm-cache";
}

// FTRM_PROBE_LIST_SKINS=VEHICLE: prints the profile's skin and the installed
// ones for that car (FTRM_VEHICLE_*); FTRM_PROBE_SKIN=SKIN: sets the car's
// skin (a game path or a zip on disk). After the map is prepared.
bool ApplyProbeSkin(Library library, FtrmModule *module) {
    if (const char *vehicleText = std::getenv("FTRM_PROBE_LIST_SKINS")) {
        const auto profile = reinterpret_cast<FtrmProfileVehicleSkinFunction>(Symbol(library, "ftrm_profile_vehicle_skin"));
        const auto list = reinterpret_cast<FtrmVehicleSkinsFunction>(Symbol(library, "ftrm_vehicle_skins"));
        if (profile == nullptr || list == nullptr) {
            std::fprintf(stderr, "the module has no skin calls\n");
            return false;
        }
        const int vehicle = std::atoi(vehicleText);
        char skin[512] = {};
        std::printf("profile skin: %d '%s'\n", profile(module, vehicle, skin, static_cast<int>(sizeof skin)), skin);
        const int count = list(module, vehicle, [](void *, const char *each) { std::printf("installed skin: %s\n", each); },
                               nullptr);
        std::printf("installed skins: %d\n", count);
    }
    if (const char *skin = std::getenv("FTRM_PROBE_SKIN")) {
        const auto set = reinterpret_cast<FtrmSetVehicleSkinFunction>(Symbol(library, "ftrm_set_vehicle_skin"));
        char error[512] = {};
        if (set == nullptr || !set(module, skin, error, static_cast<int>(sizeof error))) {
            std::fprintf(stderr, "skin: %s\n", set == nullptr ? "the module has no skin calls" : error);
            return false;
        }
        std::printf("skin set: %s\n", skin);
    }
    return true;
}

#if defined(__linux__)
// The OpenGL a host uses to show shared frames.
using GLenum = unsigned int;
using GLuint = unsigned int;
using GLint = int;
using GLsizei = int;
using GLuint64 = std::uint64_t;
constexpr GLenum kTexture2D = 0x0DE1;
constexpr GLenum kRgba8 = 0x8058;
constexpr GLenum kRgba = 0x1908;
constexpr GLenum kUnsignedByte = 0x1401;
constexpr GLenum kTextureTiling = 0x9580;
constexpr GLenum kOptimalTiling = 0x9584;
constexpr GLenum kDedicatedMemory = 0x9581;
constexpr GLenum kHandleOpaqueFd = 0x9586;
constexpr GLenum kLayoutShaderReadOnly = 0x9591;
constexpr GLenum kDeviceUuid = 0x9597;
constexpr GLenum kDriverUuid = 0x9598;
constexpr GLenum kReadFramebuffer = 0x8CA8;
constexpr GLenum kDrawFramebuffer = 0x8CA9;
constexpr GLenum kFramebuffer = 0x8D40;
constexpr GLenum kColorAttachment0 = 0x8CE0;
constexpr GLenum kColorBufferBit = 0x00004000;
constexpr GLenum kNearest = 0x2600;
constexpr GLenum kPackAlignment = 0x0D05;

struct Gl {
    void (*createMemoryObjects)(GLsizei, GLuint *);
    void (*memoryObjectParameteriv)(GLuint, GLenum, const GLint *);
    void (*importMemoryFd)(GLuint, GLuint64, GLenum, GLint);
    void (*genTextures)(GLsizei, GLuint *);
    void (*bindTexture)(GLenum, GLuint);
    void (*texParameteri)(GLenum, GLenum, GLint);
    void (*texStorageMem2D)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLuint, GLuint64);
    void (*texStorage2D)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
    void (*genSemaphores)(GLsizei, GLuint *);
    void (*deleteSemaphores)(GLsizei, const GLuint *);
    void (*deleteTextures)(GLsizei, const GLuint *);
    void (*deleteMemoryObjects)(GLsizei, const GLuint *);
    void (*importSemaphoreFd)(GLuint, GLenum, GLint);
    void (*waitSemaphore)(GLuint, GLuint, const GLuint *, GLuint, const GLuint *, const GLenum *);
    void (*signalSemaphore)(GLuint, GLuint, const GLuint *, GLuint, const GLuint *, const GLenum *);
    void (*getUnsignedBytei)(GLenum, GLuint, unsigned char *);
    void (*getUnsignedBytev)(GLenum, unsigned char *);
    void (*genFramebuffers)(GLsizei, GLuint *);
    void (*bindFramebuffer)(GLenum, GLuint);
    void (*framebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    void (*blitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, unsigned, GLenum);
    void (*readPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
    void (*pixelStorei)(GLenum, GLint);
    void (*flush)();
    void (*finish)();
    GLenum (*getError)();

    bool Load() {
        bool ok = true;
        const auto load = [&](auto &function, const char *name) {
            function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(
                    eglGetProcAddress(name));
            if (function == nullptr) {
                std::fprintf(stderr, "missing %s\n", name);
                ok = false;
            }
        };
        load(createMemoryObjects, "glCreateMemoryObjectsEXT");
        load(memoryObjectParameteriv, "glMemoryObjectParameterivEXT");
        load(importMemoryFd, "glImportMemoryFdEXT");
        load(genTextures, "glGenTextures");
        load(bindTexture, "glBindTexture");
        load(texParameteri, "glTexParameteri");
        load(texStorageMem2D, "glTexStorageMem2DEXT");
        load(texStorage2D, "glTexStorage2D");
        load(genSemaphores, "glGenSemaphoresEXT");
        load(deleteSemaphores, "glDeleteSemaphoresEXT");
        load(deleteTextures, "glDeleteTextures");
        load(deleteMemoryObjects, "glDeleteMemoryObjectsEXT");
        load(importSemaphoreFd, "glImportSemaphoreFdEXT");
        load(waitSemaphore, "glWaitSemaphoreEXT");
        load(signalSemaphore, "glSignalSemaphoreEXT");
        load(getUnsignedBytei, "glGetUnsignedBytei_vEXT");
        load(getUnsignedBytev, "glGetUnsignedBytevEXT");
        load(genFramebuffers, "glGenFramebuffers");
        load(bindFramebuffer, "glBindFramebuffer");
        load(framebufferTexture2D, "glFramebufferTexture2D");
        load(blitFramebuffer, "glBlitFramebuffer");
        load(readPixels, "glReadPixels");
        load(pixelStorei, "glPixelStorei");
        load(flush, "glFlush");
        load(finish, "glFinish");
        load(getError, "glGetError");
        return ok;
    }
};

// A surfaceless OpenGL 4.5 context on the first hardware EGL device.
EGLDisplay gDisplay = EGL_NO_DISPLAY;
EGLContext gContext = EGL_NO_CONTEXT;

void DropContext() {
    eglMakeCurrent(gDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(gDisplay, gContext);
    gContext = EGL_NO_CONTEXT;
}

bool MakeContext() {
    const auto queryDevices = reinterpret_cast<PFNEGLQUERYDEVICESEXTPROC>(
            eglGetProcAddress("eglQueryDevicesEXT"));
    const auto queryDeviceString = reinterpret_cast<PFNEGLQUERYDEVICESTRINGEXTPROC>(
            eglGetProcAddress("eglQueryDeviceStringEXT"));
    EGLDeviceEXT devices[16];
    EGLint count = 0;
    if (queryDevices == nullptr || !queryDevices(16, devices, &count)) return false;
    for (EGLint index = 0; index < count; ++index) {
        const char *extensions = queryDeviceString(devices[index], EGL_EXTENSIONS);
        if (extensions != nullptr && std::strstr(extensions, "EGL_MESA_device_software")) continue;
        EGLDisplay display = eglGetPlatformDisplay(EGL_PLATFORM_DEVICE_EXT, devices[index], nullptr);
        if (display == EGL_NO_DISPLAY || !eglInitialize(display, nullptr, nullptr) ||
            !eglBindAPI(EGL_OPENGL_API)) {
            continue;
        }
        const EGLint attributes[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 5,
                                     EGL_CONTEXT_OPENGL_PROFILE_MASK,
                                     EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
        EGLContext context = eglCreateContext(display, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attributes);
        if (context == EGL_NO_CONTEXT) continue;
        if (eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context)) {
            gDisplay = display;
            gContext = context;
            return true;
        }
    }
    return false;
}

int ProbeFrame(Library library, const char *packs, const char *map, const char *out,
               double raceTimeMs, int width, int height, int frames) {
    const auto create = reinterpret_cast<FtrmCreateFunction>(Symbol(library, "ftrm_create"));
    const auto openDevice = reinterpret_cast<FtrmOpenDeviceFunction>(
            Symbol(library, "ftrm_open_device"));
    const auto selectDevice = reinterpret_cast<FtrmSelectDeviceFunction>(
            Symbol(library, "ftrm_select_device"));
    const auto prepare = reinterpret_cast<FtrmPrepareFunction>(Symbol(library, "ftrm_prepare"));
    const auto upload = reinterpret_cast<FtrmUploadFunction>(Symbol(library, "ftrm_upload"));
    const auto setControls = reinterpret_cast<FtrmSetControlsFunction>(
            Symbol(library, "ftrm_set_controls"));
    const auto shareFrames = reinterpret_cast<FtrmShareFramesFunction>(
            Symbol(library, "ftrm_share_frames"));
    const auto drawShared = reinterpret_cast<FtrmDrawSharedFunction>(
            Symbol(library, "ftrm_draw_shared"));
    const auto frameReleased = reinterpret_cast<FtrmFrameReleasedFunction>(
            Symbol(library, "ftrm_frame_released"));
    const auto carState = reinterpret_cast<FtrmCarStateFunction>(Symbol(library, "ftrm_car_state"));
    const auto release = reinterpret_cast<FtrmReleaseFunction>(Symbol(library, "ftrm_release"));
    const auto destroy = reinterpret_cast<FtrmDestroyFunction>(Symbol(library, "ftrm_destroy"));
    if (!create || !openDevice || !selectDevice || !prepare || !upload || !setControls || !shareFrames ||
        !drawShared || !frameReleased || !carState || !release || !destroy) {
        std::fprintf(stderr, "not a version 3 module\n");
        return 1;
    }
    // As ForeverTAS starts: a first OpenGL context tells the GPU, the module
    // opens its device there, then the context frames are shown in is made.
    // FTRM_PROBE_NO_OPEN_DEVICE skips ftrm_open_device (NVIDIA's OpenGL
    // then never sees the semaphores it signals: the first reuse hangs).
    if (!MakeContext()) {
        std::fprintf(stderr, "no OpenGL 4.5 context (EGL)\n");
        return 1;
    }
    Gl gl{};
    if (!gl.Load()) return 1;
    unsigned char deviceUuid[16] = {};
    unsigned char driverUuid[16] = {};
    gl.getUnsignedBytei(kDeviceUuid, 0, deviceUuid);
    gl.getUnsignedBytev(kDriverUuid, driverUuid);
    if (!std::getenv("FTRM_PROBE_NO_OPEN_DEVICE")) {
        DropContext();
        std::printf("open device: %s\n", openDevice(deviceUuid, driverUuid) ? "yes" : "failed");
        if (!MakeContext() || !gl.Load()) {
            std::fprintf(stderr, "no OpenGL 4.5 context (EGL)\n");
            return 1;
        }
    }

    char error[1024] = {};
    auto start = std::chrono::steady_clock::now();
    FtrmModule *module = create(packs, CacheDirectory(), error, sizeof error);
    if (module == nullptr) {
        std::fprintf(stderr, "create: %s\n", error);
        return 1;
    }
    std::printf("select device: %s\n",
                selectDevice(module, deviceUuid, driverUuid) ? "the OpenGL context's" : "not found");
    if (!prepare(module, map, 0, error, sizeof error) || !upload(module, error, sizeof error)) {
        std::fprintf(stderr, "prepare: %s\n", error);
        return 1;
    }
    std::printf("prepare: %.0f ms\n", Ms(start));
    if (!ApplyProbeSkin(library, module)) return 1;

    const FtrmControl controls[] = {{0, FTRM_ACCELERATE, 1}};
    setControls(module, controls, 1);

    FtrmSharedFrames shared{};
    // FTRM_PROBE_SLOTS: how many shared frames (default 2).
    const char *slotsSetting = std::getenv("FTRM_PROBE_SLOTS");
    const int slotCount = slotsSetting != nullptr ? std::atoi(slotsSetting) : 2;
    struct Slot {
        GLuint memory = 0, texture = 0, ready = 0, released = 0;
    };
    std::vector<Slot> slots;
    // The module's frames, imported (again after it replaced them).
    const auto importFrames = [&]() {
        for (Slot &slot : slots) {
            gl.deleteTextures(1, &slot.texture);
            gl.deleteMemoryObjects(1, &slot.memory);
            gl.deleteSemaphores(1, &slot.ready);
            gl.deleteSemaphores(1, &slot.released);
        }
        slots.clear();
        if (!shareFrames(module, width, height, slotCount, &shared, error, sizeof error)) {
            std::fprintf(stderr, "share frames: %s\n", error);
            return false;
        }
        slots.resize(static_cast<std::size_t>(shared.count));
        for (int index = 0; index < shared.count; ++index) {
            Slot &slot = slots[static_cast<std::size_t>(index)];
            if (std::getenv("FTRM_PROBE_TRACE")) {
                std::printf("slot %d: memory fd %lld, ready fd %lld, released fd %lld\n", index,
                            shared.memory[index], shared.ready[index], shared.released[index]);
            }
            gl.createMemoryObjects(1, &slot.memory);
            const GLint dedicated = 1;
            gl.memoryObjectParameteriv(slot.memory, kDedicatedMemory, &dedicated);
            gl.importMemoryFd(slot.memory, shared.memorySize, kHandleOpaqueFd,
                              static_cast<GLint>(shared.memory[index]));
            gl.genTextures(1, &slot.texture);
            gl.bindTexture(kTexture2D, slot.texture);
            gl.texParameteri(kTexture2D, kTextureTiling, kOptimalTiling);
            gl.texStorageMem2D(kTexture2D, 1, kRgba8, shared.width, shared.height, slot.memory, 0);
            gl.genSemaphores(1, &slot.ready);
            gl.genSemaphores(1, &slot.released);
            gl.importSemaphoreFd(slot.ready, kHandleOpaqueFd, static_cast<GLint>(shared.ready[index]));
            gl.importSemaphoreFd(slot.released, kHandleOpaqueFd,
                                 static_cast<GLint>(shared.released[index]));
        }
        return true;
    };
    if (!importFrames()) return 1;
    // The host's own texture, top row first, as the race view keeps it.
    GLuint hostTexture = 0, hostFramebuffer = 0, readFramebuffer = 0;
    gl.genTextures(1, &hostTexture);
    gl.bindTexture(kTexture2D, hostTexture);
    gl.texStorage2D(kTexture2D, 1, kRgba8, width, height);
    gl.genFramebuffers(1, &hostFramebuffer);
    gl.bindFramebuffer(kFramebuffer, hostFramebuffer);
    gl.framebufferTexture2D(kFramebuffer, kColorAttachment0, kTexture2D, hostTexture, 0);
    gl.genFramebuffers(1, &readFramebuffer);
    if (gl.getError() != 0) {
        std::fprintf(stderr, "OpenGL import failed\n");
        return 1;
    }
    std::printf("shared frames: %d of %dx%d, %llu bytes each, imported\n", shared.count,
                shared.width, shared.height, shared.memorySize);

    start = std::chrono::steady_clock::now();
    for (int frame = 0; frame < frames; ++frame) {
        FtrmFrame view{};
        // A camera behind and above the start, looking ahead.
        FtrmCarState car{};
        const bool known = carState(module, &car) != 0;
        const float x = known ? car.position[0] : 0.0f;
        const float y = known ? car.position[1] : 0.0f;
        const float z = known ? car.position[2] : 0.0f;
        view.camera = {{x - 12.0f, y + 6.0f, z - 12.0f}, {x, y, z}, {0.0f, 1.0f, 0.0f}, 60.0f, 0.2f, 50000.0f};
        ApplyProbeCamera(&view.camera);
        // Forward to the requested time: from the start, or from the
        // countdown's beginning for a countdown moment.
        view.raceTimeMs = (raceTimeMs < 0.0 ? -2600.0 : 0.0) +
                (raceTimeMs - (raceTimeMs < 0.0 ? -2600.0 : 0.0)) * (frame + 1) / frames;
        view.showCar = 1;
        int index = -1;
        int drawn = drawShared(module, &view, &index, error, sizeof error);
        if (drawn == FTRM_DRAW_FRAMES_REPLACED) {
            // The module's device was lost and made again.
            std::printf("frame %d: frames replaced, imported again\n", frame);
            if (!importFrames()) return 1;
            drawn = drawShared(module, &view, &index, error, sizeof error);
        }
        if (drawn != 1) {
            std::fprintf(stderr, "draw: %s\n", error);
            return 1;
        }
        if (std::getenv("FTRM_PROBE_TRACE")) std::printf("frame %d drawn into slot %d\n", frame, index);
        Slot &slot = slots[static_cast<std::size_t>(index)];
        gl.waitSemaphore(slot.ready, 0, nullptr, 1, &slot.texture, &kLayoutShaderReadOnly);
        gl.bindFramebuffer(kReadFramebuffer, readFramebuffer);
        gl.framebufferTexture2D(kReadFramebuffer, kColorAttachment0, kTexture2D, slot.texture, 0);
        gl.bindFramebuffer(kDrawFramebuffer, hostFramebuffer);
        gl.blitFramebuffer(0, 0, width, height, 0, height, width, 0, kColorBufferBit, kNearest);
        gl.signalSemaphore(slot.released, 0, nullptr, 1, &slot.texture, &kLayoutShaderReadOnly);
        gl.flush();
        frameReleased(module, index);

    }
    gl.finish();
    std::printf("%d frames: %.2f ms each (draw + OpenGL wait, blit, release)\n", frames,
                Ms(start) / frames);
    FtrmCarState car{};
    if (carState(module, &car)) {
        std::printf("car at %.1f ms: tick %u, (%.2f, %.2f, %.2f)\n", car.raceTimeMs, car.tick,
                    car.position[0], car.position[1], car.position[2]);
    }
    std::vector<unsigned char> pixels(static_cast<std::size_t>(width) * height * 4);
    gl.bindFramebuffer(kReadFramebuffer, hostFramebuffer);
    gl.pixelStorei(kPackAlignment, 1);
    gl.readPixels(0, 0, width, height, kRgba, kUnsignedByte, pixels.data());
    // The host texture's row 0 is the image's top row.
    std::FILE *file = std::fopen(out, "wb");
    if (file == nullptr) return 1;
    std::fprintf(file, "P6\n%d %d\n255\n", width, height);
    for (std::size_t pixel = 0; pixel < pixels.size() / 4; ++pixel) {
        std::fwrite(&pixels[pixel * 4], 1, 3, file);
    }
    std::fclose(file);
    std::printf("wrote %s\n", out);
    PrintOpacity(pixels);
    release(module);
    destroy(module);
    return 0;
}
#endif

// The flat map (the Simplified view's): triangles, meshes and a picture of
// it from above (orthographic, z-buffered, the host's fixed light).
#if defined(__linux__)
// check: on each GPU, a test frame of one colour (ftrm_share_test),
// imported into OpenGL on the first hardware EGL device and read back.
int ProbeCheck(Library library) {
    const auto gpuCount = reinterpret_cast<FtrmGpuCountFunction>(Symbol(library, "ftrm_gpu_count"));
    const auto gpuInfo = reinterpret_cast<FtrmGpuInfoFunction>(Symbol(library, "ftrm_gpu_info"));
    const auto shareTest = reinterpret_cast<FtrmShareTestFunction>(Symbol(library, "ftrm_share_test"));
    const auto shareTestEnd = reinterpret_cast<FtrmShareTestEndFunction>(Symbol(library, "ftrm_share_test_end"));
    if (!gpuCount || !gpuInfo || !shareTest || !shareTestEnd) {
        std::fprintf(stderr, "the module has no share test\n");
        return 1;
    }
    const unsigned char colour[4] = {37, 142, 201, 255};
    int passed = 0;
    for (int gpu = 1; gpu <= gpuCount(); ++gpu) {
        FtrmGpuInfo info{};
        gpuInfo(gpu, &info);
        char error[1024] = {};
        FtrmSharedFrames frame{};
        FtrmShareTest *test = shareTest(gpu, 64, 64, colour, 0, &frame, error, sizeof error);
        if (test == nullptr) {
            std::printf("GPU %d %s%s: no test frame: %s\n", gpu, info.name, info.software ? " (CPU)" : "", error);
            continue;
        }
        Gl gl{};
        if (!MakeContext() || !gl.Load()) {
            std::fprintf(stderr, "no OpenGL 4.5 context (EGL)\n");
            return 1;
        }
        GLuint memory = 0u, texture = 0u, ready = 0u, framebuffer = 0u;
        gl.createMemoryObjects(1, &memory);
        const GLint dedicated = 1;
        gl.memoryObjectParameteriv(memory, kDedicatedMemory, &dedicated);
        gl.importMemoryFd(memory, frame.memorySize, kHandleOpaqueFd, static_cast<GLint>(frame.memory[0]));
        gl.genTextures(1, &texture);
        gl.bindTexture(kTexture2D, texture);
        gl.texParameteri(kTexture2D, kTextureTiling, kOptimalTiling);
        gl.texStorageMem2D(kTexture2D, 1, kRgba8, frame.width, frame.height, memory, 0);
        gl.genSemaphores(1, &ready);
        gl.importSemaphoreFd(ready, kHandleOpaqueFd, static_cast<GLint>(frame.ready[0]));
        close(static_cast<int>(frame.released[0]));
        const GLenum layout = kLayoutShaderReadOnly;
        gl.waitSemaphore(ready, 0, nullptr, 1, &texture, &layout);
        gl.genFramebuffers(1, &framebuffer);
        gl.bindFramebuffer(0x8D40, framebuffer);  // GL_FRAMEBUFFER
        gl.framebufferTexture2D(0x8D40, 0x8CE0, kTexture2D, texture, 0);  // COLOR_ATTACHMENT0
        unsigned char pixel[4] = {};
        gl.readPixels(32, 32, 1, 1, 0x1908, 0x1401, pixel);  // RGBA, UNSIGNED_BYTE
        const GLenum glError = gl.getError();
        bool arrived = glError == 0u;
        for (int c = 0; c < 4; ++c) arrived = arrived && std::abs(int(pixel[c]) - int(colour[c])) <= 2;
        std::printf("GPU %d %s%s: read %d %d %d %d (wrote %d %d %d %d), GL error 0x%x: frames %s\n", gpu, info.name,
                    info.software ? " (CPU)" : "", pixel[0], pixel[1], pixel[2], pixel[3], colour[0], colour[1],
                    colour[2], colour[3], glError, arrived ? "arrive" : "DO NOT arrive");
        passed += arrived ? 1 : 0;
        gl.deleteTextures(1, &texture);
        gl.deleteSemaphores(1, &ready);
        gl.deleteMemoryObjects(1, &memory);
        gl.finish();
        DropContext();
        shareTestEnd(test);
    }
    return passed > 0 ? 0 : 1;
}
#endif

// maps: the device kept for the run (ftrm_open_device, as ForeverTAS opens
// it), then each map in turn, the next one prepared on another thread while
// the previous one is released and destroyed (a second map's load), a few
// frames of each drawn into memory.
int ProbeMaps(Library library, const char *packs, int count, char **maps) {
    const auto openDevice = reinterpret_cast<FtrmOpenDeviceFunction>(Symbol(library, "ftrm_open_device"));
    const auto create = reinterpret_cast<FtrmCreateFunction>(Symbol(library, "ftrm_create"));
    const auto prepare = reinterpret_cast<FtrmPrepareFunction>(Symbol(library, "ftrm_prepare"));
    const auto upload = reinterpret_cast<FtrmUploadFunction>(Symbol(library, "ftrm_upload"));
    const auto setControls = reinterpret_cast<FtrmSetControlsFunction>(Symbol(library, "ftrm_set_controls"));
    const auto drawPixels = reinterpret_cast<FtrmDrawPixelsFunction>(Symbol(library, "ftrm_draw_pixels"));
    const auto release = reinterpret_cast<FtrmReleaseFunction>(Symbol(library, "ftrm_release"));
    const auto destroy = reinterpret_cast<FtrmDestroyFunction>(Symbol(library, "ftrm_destroy"));
    const unsigned char zeros[16] = {};
    if (openDevice == nullptr || openDevice(zeros, zeros) == 0) {
        std::fprintf(stderr, "no kept device\n");
        return 1;
    }
    char error[1024] = {};
    FtrmModule *previous = nullptr;
    std::vector<unsigned char> pixels(320u * 180u * 4u);
    for (int index = 0; index < count; ++index) {
        FtrmModule *module = nullptr;
        bool prepared = false;
        // the next map made and prepared on a loader thread while the
        // previous one goes on this one
        std::thread loader([&] {
            module = create(packs, CacheDirectory(), error, sizeof error);
            prepared = module != nullptr && prepare(module, maps[index], 0, error, sizeof error);
        });
        if (previous != nullptr) {
            release(previous);
            destroy(previous);
            previous = nullptr;
        }
        loader.join();
        if (!prepared || !upload(module, error, sizeof error)) {
            std::fprintf(stderr, "map %d: %s\n", index, error);
            return 1;
        }
        const FtrmControl controls[] = {{0, FTRM_ACCELERATE, 1}};
        setControls(module, controls, 1);
        bool varied = false;
        for (int frame = 0; frame < 10; ++frame) {
            FtrmFrame view{};
            view.camera = {{0.0f, 200.0f, 0.0f}, {500.0f, 9.0f, 500.0f}, {0.0f, 1.0f, 0.0f}, 60.0f, 0.2f, 50000.0f};
            view.raceTimeMs = 500.0 + frame * 100.0;
            int drawn = drawPixels(module, &view, 320, 180, pixels.data(), 320 * 4, error, sizeof error);
            if (drawn == FTRM_DRAW_FRAMES_REPLACED)
                drawn = drawPixels(module, &view, 320, 180, pixels.data(), 320 * 4, error, sizeof error);
            if (drawn != 1) {
                std::fprintf(stderr, "map %d frame %d: %s\n", index, frame, error);
                return 1;
            }
        }
        for (std::size_t pixel = 1; pixel < pixels.size() / 4 && !varied; ++pixel)
            varied = std::memcmp(&pixels[0], &pixels[pixel * 4], 3) != 0;
        std::printf("map %d (%s): drawn%s\n", index, maps[index], varied ? "" : " (blank)");
        previous = module;
    }
    if (previous != nullptr) {
        release(previous);
        destroy(previous);
    }
    return 0;
}

int ProbeFlatCar(Library library, const char *packs, const char *map, bool requireCar) {
    const auto legacy = reinterpret_cast<FtrmFlatMapCreateFunction>(Symbol(library, "ftrm_flat_map_create"));
    const auto extended = reinterpret_cast<FtrmFlatMapCreateWithVehicleFunction>(
            Symbol(library, "ftrm_flat_map_create_with_vehicle"));
    const auto count = reinterpret_cast<FtrmFlatMapMeshCountFunction>(Symbol(library, "ftrm_flat_map_mesh_count"));
    const auto mesh = reinterpret_cast<FtrmFlatMapMeshFunction>(Symbol(library, "ftrm_flat_map_mesh"));
    const auto destroy = reinterpret_cast<FtrmFlatMapDestroyFunction>(Symbol(library, "ftrm_flat_map_destroy"));
    const auto fail = [](const char *why) {
        std::fprintf(stderr, "flat car: %s\n", why);
        return 1;
    };
    if (!legacy || !extended || !count || !mesh || !destroy) return fail("missing flat car API");
    char error[1024] = {};
    std::unique_ptr<FtrmFlatMap, FtrmFlatMapDestroyFunction> before(legacy(packs, map, error, sizeof error), destroy);
    if (!before) return fail(error);
    std::unique_ptr<FtrmFlatMap, FtrmFlatMapDestroyFunction> after(extended(packs, map, error, sizeof error), destroy);
    if (!after) return fail(error);
    const int worldCount = count(before.get()), totalCount = count(after.get());
    if (worldCount <= 0 || totalCount < worldCount) return fail("missing world mesh");
    std::size_t carTriangles = 0u;
    float low[3] = {1e30f, 1e30f, 1e30f}, high[3] = {-1e30f, -1e30f, -1e30f};
    for (int i = 0; i < totalCount; ++i) {
        const FtrmFlatVertex *actual = nullptr;
        int n = 0, flags = 0;
        if (!mesh(after.get(), i, &actual, &n, &flags) || !actual || n <= 0 || n % 3 != 0)
            return fail("invalid mesh");
        if (i < worldCount) {
            const FtrmFlatVertex *expected = nullptr;
            int m = 0, legacyFlags = 0;
            if ((flags & FTRM_FLAT_VEHICLE) != 0 ||
                !mesh(before.get(), i, &expected, &m, &legacyFlags) || !expected || m != n || legacyFlags != flags ||
                std::memcmp(expected, actual, static_cast<std::size_t>(n) * sizeof(*actual)) != 0)
                return fail("world mesh changed");
            continue;
        }
        if ((flags & FTRM_FLAT_VEHICLE) == 0) return fail("extra false world mesh");
        carTriangles += static_cast<std::size_t>(n) / 3u;
        for (int v = 0; v < n; ++v) {
            for (int j = 0; j < 3; ++j) {
                const float coordinate = actual[v].position[j];
                if (!std::isfinite(coordinate) || std::abs(coordinate) > 12.0f)
                    return fail("vehicle mesh is not chassis-local");
                low[j] = std::min(low[j], coordinate);
                high[j] = std::max(high[j], coordinate);
            }
        }
    }
    if (carTriangles == 0u) {
        if (requireCar) return fail("expected car from the game assets");
        std::printf("flat car: %d world meshes byte-exact, unavailable car\n", worldCount);
        return 0;
    }
    if (carTriangles < 200u || high[0] - low[0] < 0.7f || high[1] - low[1] < 0.4f || high[2] - low[2] < 2.0f)
        return fail("incomplete car geometry");
    std::printf("flat car: %d world meshes byte-exact, %zu car triangles, bounds (%.3f %.3f %.3f)..(%.3f %.3f %.3f)\n",
                worldCount, carTriangles, low[0], low[1], low[2], high[0], high[1], high[2]);
    return 0;
}

int ProbeFlat(Library library, const char *packs, const char *map, const char *out, int size) {
    const auto create = reinterpret_cast<FtrmFlatMapCreateFunction>(Symbol(library, "ftrm_flat_map_create"));
    const auto count = reinterpret_cast<FtrmFlatMapMeshCountFunction>(Symbol(library, "ftrm_flat_map_mesh_count"));
    const auto mesh = reinterpret_cast<FtrmFlatMapMeshFunction>(Symbol(library, "ftrm_flat_map_mesh"));
    const auto destroy = reinterpret_cast<FtrmFlatMapDestroyFunction>(Symbol(library, "ftrm_flat_map_destroy"));
    if (!create || !count || !mesh || !destroy) {
        std::fprintf(stderr, "the module has no flat map\n");
        return 1;
    }
    char error[1024] = {};
    const auto start = std::chrono::steady_clock::now();
    FtrmFlatMap *flat = create(packs, map, error, sizeof error);
    if (flat == nullptr) {
        std::fprintf(stderr, "flat map: %s\n", error);
        return 1;
    }
    std::printf("flat map: %.0f ms, %d meshes\n", Ms(start), count(flat));
    float minimum[3] = {1e30f, 1e30f, 1e30f}, maximum[3] = {-1e30f, -1e30f, -1e30f};
    std::size_t triangles = 0u;
    for (int i = 0; i < count(flat); ++i) {
        const FtrmFlatVertex *vertices = nullptr;
        int vertexCount = 0, flags = 0;
        if (!mesh(flat, i, &vertices, &vertexCount, &flags)) continue;
        std::printf("  mesh %d: %d triangles%s\n", i, vertexCount / 3, (flags & FTRM_FLAT_TRANSLUCENT) ? ", translucent" : "");
        triangles += static_cast<std::size_t>(vertexCount / 3);
        for (int v = 0; v < vertexCount; ++v)
            for (int a = 0; a < 3; ++a) {
                minimum[a] = std::min(minimum[a], vertices[v].position[a]);
                maximum[a] = std::max(maximum[a], vertices[v].position[a]);
            }
    }
    std::printf("  %zu triangles, x %.0f..%.0f, y %.0f..%.0f, z %.0f..%.0f\n", triangles, minimum[0], maximum[0],
                minimum[1], maximum[1], minimum[2], maximum[2]);
    // from above: x right, z down; nearer (higher y) wins
    const float extent = std::max(maximum[0] - minimum[0], maximum[2] - minimum[2]);
    const float scale = (size - 1) / std::max(extent, 1.0f);
    std::vector<float> depth(static_cast<std::size_t>(size) * size, -1e30f);
    std::vector<unsigned char> image(static_cast<std::size_t>(size) * size * 3, 40);
    const float light[3] = {0.35f, 0.85f, 0.4f};
    for (int pass = 0; pass < 2; ++pass)   // opaque, then translucent blended over
        for (int i = 0; i < count(flat); ++i) {
            const FtrmFlatVertex *vertices = nullptr;
            int vertexCount = 0, flags = 0;
            if (!mesh(flat, i, &vertices, &vertexCount, &flags)) continue;
            if (((flags & FTRM_FLAT_TRANSLUCENT) != 0) != (pass == 1)) continue;
            for (int t = 0; t + 2 < vertexCount; t += 3) {
                float sx[3], sy[3], sz[3];
                for (int c = 0; c < 3; ++c) {
                    sx[c] = (vertices[t + c].position[0] - minimum[0]) * scale;
                    sy[c] = (vertices[t + c].position[2] - minimum[2]) * scale;
                    sz[c] = vertices[t + c].position[1];
                }
                const float area = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
                if (std::fabs(area) < 1e-6f) continue;
                const int x0 = std::max(0, static_cast<int>(std::floor(std::min({sx[0], sx[1], sx[2]}))));
                const int x1 = std::min(size - 1, static_cast<int>(std::ceil(std::max({sx[0], sx[1], sx[2]}))));
                const int y0 = std::max(0, static_cast<int>(std::floor(std::min({sy[0], sy[1], sy[2]}))));
                const int y1 = std::min(size - 1, static_cast<int>(std::ceil(std::max({sy[0], sy[1], sy[2]}))));
                const float *n = vertices[t].normal;
                const float shade = 0.55f + 0.45f * std::max(0.0f, n[0] * light[0] + n[1] * light[1] + n[2] * light[2]);
                for (int y = y0; y <= y1; ++y)
                    for (int x = x0; x <= x1; ++x) {
                        const float px = x + 0.5f, py = y + 0.5f;
                        const float w0 = ((sx[1] - px) * (sy[2] - py) - (sx[2] - px) * (sy[1] - py)) / area;
                        const float w1 = ((sx[2] - px) * (sy[0] - py) - (sx[0] - px) * (sy[2] - py)) / area;
                        const float w2 = 1.0f - w0 - w1;
                        if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) continue;
                        const float z = w0 * sz[0] + w1 * sz[1] + w2 * sz[2];
                        const std::size_t at = static_cast<std::size_t>(y) * size + x;
                        if (z < depth[at]) continue;
                        const unsigned char *rgba = vertices[t].color;
                        const float alpha = rgba[3] / 255.0f;
                        if (pass == 0) depth[at] = z;
                        for (int c = 0; c < 3; ++c) {
                            const float value = std::min(255.0f, rgba[c] * shade);
                            image[at * 3 + c] = static_cast<unsigned char>(pass == 0 ? value
                                    : image[at * 3 + c] * (1.0f - alpha) + value * alpha);
                        }
                    }
            }
        }
    destroy(flat);
    std::FILE *file = std::fopen(out, "wb");
    if (file == nullptr) return 1;
    std::fprintf(file, "P6\n%d %d\n255\n", size, size);
    std::fwrite(image.data(), 1, image.size(), file);
    std::fclose(file);
    std::printf("wrote %s\n", out);
    return 0;
}

int ProbeVideo(Library library, const char *packs, const char *map, const char *out,
               int argc, char **argv) {
    const auto exportVideo = reinterpret_cast<FtrmExportVideoFunction>(
            Symbol(library, "ftrm_export_video"));
    if (exportVideo == nullptr) {
        std::fprintf(stderr, "the module cannot export video\n");
        return 1;
    }
    FtrmVideoSettings settings{};
    settings.packsDirectory = packs;
    settings.cacheDirectory = CacheDirectory();
    settings.mapPath = map;
    settings.outputPath = out;
    settings.durationMs = argc > 6 ? std::atoi(argv[6]) : 1000;
    settings.camera = argc > 7 ? std::atoi(argv[7]) : 1;
    settings.width = argc > 8 ? std::atoi(argv[8]) : 1280;
    settings.height = argc > 9 ? std::atoi(argv[9]) : 720;
    settings.framesPerSecond = argc > 10 ? std::atoi(argv[10]) : 30;
    settings.codec = argc > 11 && std::string(argv[11]) == "h264" ? FTRM_VIDEO_H264 : FTRM_VIDEO_AV1;
    // Accelerate from the start.
    const FtrmControl controls[] = {{0, FTRM_ACCELERATE, 1}};
    settings.controls = controls;
    settings.controlCount = 1;
    char error[1024] = {};
    const auto start = std::chrono::steady_clock::now();
    const int done = exportVideo(
            &settings,
            [](void *, int frames, int count) {
                if (frames == 1 || frames == count || frames % 60 == 0) {
                    std::printf("frame %d/%d\n", frames, count);
                }
            },
            nullptr, nullptr, error, sizeof error);
    if (!done) {
        std::fprintf(stderr, "export: %s\n", error);
        return 1;
    }
    std::printf("export: %.0f ms\n", Ms(start));
    return 0;
}

}  // namespace

// Frames drawn on the module's own device and copied to memory
// (ftrm_draw_pixels), no OpenGL: the last one written to `out`.
int ProbePixels(Library library, const char *packs, const char *map, const char *out,
                double raceTimeMs, int width, int height, int frames) {
    const auto create = reinterpret_cast<FtrmCreateFunction>(Symbol(library, "ftrm_create"));
    const auto prepare = reinterpret_cast<FtrmPrepareFunction>(Symbol(library, "ftrm_prepare"));
    const auto upload = reinterpret_cast<FtrmUploadFunction>(Symbol(library, "ftrm_upload"));
    const auto setControls = reinterpret_cast<FtrmSetControlsFunction>(
            Symbol(library, "ftrm_set_controls"));
    const auto drawPixels = reinterpret_cast<FtrmDrawPixelsFunction>(Symbol(library, "ftrm_draw_pixels"));
    const auto carState = reinterpret_cast<FtrmCarStateFunction>(Symbol(library, "ftrm_car_state"));
    const auto release = reinterpret_cast<FtrmReleaseFunction>(Symbol(library, "ftrm_release"));
    const auto destroy = reinterpret_cast<FtrmDestroyFunction>(Symbol(library, "ftrm_destroy"));
    if (!create || !prepare || !upload || !setControls || !drawPixels || !carState || !release || !destroy) {
        std::fprintf(stderr, "the module draws no frames into memory (ftrm_draw_pixels)\n");
        return 1;
    }
    char error[1024] = {};
    auto start = std::chrono::steady_clock::now();
    FtrmModule *module = create(packs, CacheDirectory(), error, sizeof error);
    if (module == nullptr) {
        std::fprintf(stderr, "create: %s\n", error);
        return 1;
    }
    if (!prepare(module, map, 0, error, sizeof error) || !upload(module, error, sizeof error)) {
        std::fprintf(stderr, "prepare: %s\n", error);
        return 1;
    }
    std::printf("prepare: %.0f ms\n", Ms(start));
    if (!ApplyProbeSkin(library, module)) return 1;
    // FTRM_PROBE_STEER_AT=ms: full left from then (what FTRM_PROBE_EDIT
    // changes to, from the start).
    const char *steerAt = std::getenv("FTRM_PROBE_STEER_AT");
    const FtrmControl controls[] = {{0, FTRM_ACCELERATE, 1},
                                    {steerAt != nullptr ? std::atoi(steerAt) : 0, FTRM_STEER, -65536}};
    // FTRM_PROBE_NO_INPUT: the car stays at the start (as a race left alone).
    if (std::getenv("FTRM_PROBE_NO_INPUT") == nullptr) setControls(module, controls, steerAt != nullptr ? 2 : 1);
    std::vector<unsigned char> pixels(static_cast<std::size_t>(width) * height * 4);
    start = std::chrono::steady_clock::now();
    for (int frame = 0; frame < frames; ++frame) {
        FtrmFrame view{};
        FtrmCarState car{};
        const bool known = carState(module, &car) != 0;
        const float x = known ? car.position[0] : 0.0f;
        const float y = known ? car.position[1] : 0.0f;
        const float z = known ? car.position[2] : 0.0f;
        view.camera = {{x - 12.0f, y + 6.0f, z - 12.0f}, {x, y, z}, {0.0f, 1.0f, 0.0f}, 60.0f, 0.2f, 50000.0f};
        ApplyProbeCamera(&view.camera);
        // Forward to the requested time: from the start, or from the
        // countdown's beginning for a countdown moment.
        view.raceTimeMs = (raceTimeMs < 0.0 ? -2600.0 : 0.0) +
                (raceTimeMs - (raceTimeMs < 0.0 ? -2600.0 : 0.0)) * (frame + 1) / frames;
        view.showCar = 1;
        // FTRM_PROBE_GAME_CAMERA=N: TMUF's race camera N instead
        if (const char *game = std::getenv("FTRM_PROBE_GAME_CAMERA")) view.gameCamera = std::atoi(game);
        int drawn = drawPixels(module, &view, width, height, pixels.data(), width * 4, error, sizeof error);
        if (drawn == FTRM_DRAW_FRAMES_REPLACED) {
            std::printf("frame %d: the device was made again\n", frame);
            drawn = drawPixels(module, &view, width, height, pixels.data(), width * 4, error, sizeof error);
        }
        if (drawn != 1) {
            std::fprintf(stderr, "draw: %s\n", error);
            return 1;
        }
    }
    std::printf("%d frames: %.2f ms each (draw and copy)\n", frames, Ms(start) / frames);
    if (steerAt != nullptr) {
        FtrmCarState car{};
        carState(module, &car);
        std::printf("car at %.4f %.4f %.4f\n", car.position[0], car.position[1], car.position[2]);
    }
    // FTRM_PROBE_EDIT: then an input change halfway back, drawn at the same
    // moment (as when the run changes while the view stays).
    if (std::getenv("FTRM_PROBE_EDIT") != nullptr && raceTimeMs > 0.0) {
        FtrmCarState before{};
        carState(module, &before);
        const int halfway = static_cast<int>(raceTimeMs / 2.0) / 10 * 10;
        const FtrmControl edited[] = {{0, FTRM_ACCELERATE, 1}, {halfway, FTRM_STEER, -65536}};
        setControls(module, edited, 2);
        FtrmFrame view{};
        view.camera = {{before.position[0] - 12.0f, before.position[1] + 6.0f, before.position[2] - 12.0f},
                       {before.position[0], before.position[1], before.position[2]},
                       {0.0f, 1.0f, 0.0f}, 60.0f, 0.2f, 50000.0f};
        view.raceTimeMs = raceTimeMs;
        view.showCar = 1;
        if (drawPixels(module, &view, width, height, pixels.data(), width * 4, error, sizeof error) != 1) {
            std::fprintf(stderr, "edit: draw: %s\n", error);
            return 1;
        }
        FtrmCarState after{};
        carState(module, &after);
        const float dx = after.position[0] - before.position[0];
        const float dz = after.position[2] - before.position[2];
        std::printf("edit at %d ms: drawn, the car moved %.1f m, now at %.4f %.4f %.4f\n", halfway,
                    std::sqrt(dx * dx + dz * dz), after.position[0], after.position[1], after.position[2]);
    }
    // (A blank frame means nothing drew: every pixel the same.)
    bool varied = false;
    for (std::size_t pixel = 1; pixel < pixels.size() / 4 && !varied; ++pixel) {
        varied = std::memcmp(&pixels[0], &pixels[pixel * 4], 3) != 0;
    }
    std::FILE *file = std::fopen(out, "wb");
    if (file == nullptr) return 1;
    std::fprintf(file, "P6\n%d %d\n255\n", width, height);
    for (std::size_t pixel = 0; pixel < pixels.size() / 4; ++pixel) std::fwrite(&pixels[pixel * 4], 1, 3, file);
    std::fclose(file);
    std::printf("wrote %s%s\n", out, varied ? "" : " (blank)");
    PrintOpacity(pixels);
    release(module);
    destroy(module);
    return varied ? 0 : 1;
}

int main(int argc, char **argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 6) {
        std::fprintf(stderr,
                     "usage: %s <module> <packs> <map> frame <out.ppm> [raceTimeMs width height frames]\n"
                     "       %s <module> <packs> <map> video <out.mp4> [durationMs camera width height fps]\n"
                     "       %s <module> <packs> <map> pixels <out.ppm> [raceTimeMs width height frames]\n",
                     argv[0], argv[0], argv[0]);
        return 2;
    }
#if defined(_WIN32)
    HMODULE library = LoadLibraryA(argv[1]);
    if (library == nullptr) {
        std::fprintf(stderr, "LoadLibrary failed: %lu\n", GetLastError());
        return 1;
    }
#else
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) {
        std::fprintf(stderr, "%s\n", dlerror());
        return 1;
    }
#endif
    const auto version = reinterpret_cast<FtrmApiVersionFunction>(Symbol(library, "ftrm_api_version"));
    const auto label = reinterpret_cast<FtrmModeLabelFunction>(Symbol(library, "ftrm_mode_label"));
    if (!version || !label || version() != FTRM_API_VERSION) {
        std::fprintf(stderr, "not a render module of this version\n");
        return 1;
    }
    std::printf("mode: %s, API %d\n", label(), version());
    const std::string mode = argv[4];
    if (mode == "video") return ProbeVideo(library, argv[2], argv[3], argv[5], argc, argv);
    if (mode == "flat") return ProbeFlat(library, argv[2], argv[3], argv[5], argc > 6 ? std::atoi(argv[6]) : 1024);
    if (mode == "flat-car") {
        const std::string policy = argv[5];
        if (policy != "require-car" && policy != "allow-fallback") return 2;
        return ProbeFlatCar(library, argv[2], argv[3], policy == "require-car");
    }
    if (mode == "maps") return ProbeMaps(library, argv[2], argc - 5, argv + 5);
    if (mode == "pixels") {
        return ProbePixels(library, argv[2], argv[3], argv[5], argc > 6 ? std::atof(argv[6]) : 3000.0,
                           argc > 7 ? std::atoi(argv[7]) : 640, argc > 8 ? std::atoi(argv[8]) : 360,
                           argc > 9 ? std::atoi(argv[9]) : 30);
    }
#if defined(__linux__)
    if (mode == "check") return ProbeCheck(library);
    if (mode == "frame") {
        return ProbeFrame(library, argv[2], argv[3], argv[5], argc > 6 ? std::atof(argv[6]) : 3000.0,
                          argc > 7 ? std::atoi(argv[7]) : 1280, argc > 8 ? std::atoi(argv[8]) : 720,
                          argc > 9 ? std::atoi(argv[9]) : 30);
    }
#endif
    std::fprintf(stderr, "unknown mode %s\n", mode.c_str());
    return 2;
}
