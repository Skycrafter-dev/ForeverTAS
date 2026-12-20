// A render module for tests (render_module_api.h): draws nothing, and its
// video export writes a small MP4-shaped file (ftyp, mdat, moov boxes) frame
// by frame. FTRM_FAKE picks how the export ends:
//   (unset)       returns 1
//   crash-after   the file whole, then a crash before returning
//   crash-during  a crash halfway, the file cut short
// FTRM_FAKE_FRAME_MS: time per frame (default 2 ms).
#include "viewer/render_module_api.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#if defined(_WIN32)
#define FAKE_EXPORT extern "C" __declspec(dllexport)
#else
#define FAKE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

struct FtrmModule {
    int unused = 0;
};

namespace {

void Report(char *error, int size, const char *text) {
    if (error != nullptr && size > 0) std::snprintf(error, static_cast<std::size_t>(size), "%s", text);
}

void Box(std::FILE *file, const char *type, unsigned size) {
    const unsigned char header[8] = {static_cast<unsigned char>(size >> 24), static_cast<unsigned char>(size >> 16),
                                     static_cast<unsigned char>(size >> 8), static_cast<unsigned char>(size),
                                     static_cast<unsigned char>(type[0]), static_cast<unsigned char>(type[1]),
                                     static_cast<unsigned char>(type[2]), static_cast<unsigned char>(type[3])};
    std::fwrite(header, 1, 8, file);
}

}  // namespace

// Draws through ftrm_render, into the host's framebuffer: version 2.
FAKE_EXPORT int ftrm_api_version(void) { return FTRM_API_VERSION; }
FAKE_EXPORT const char *ftrm_mode_label(void) { return "Fake"; }
FAKE_EXPORT FtrmModule *ftrm_create(const char *, const char *, char *, int) { return new FtrmModule; }
FAKE_EXPORT int ftrm_prepare(FtrmModule *, const char *, int, char *, int) { return 1; }
FAKE_EXPORT int ftrm_upload(FtrmModule *, char *, int) { return 1; }
FAKE_EXPORT void ftrm_set_controls(FtrmModule *, const FtrmControl *, int) {}
FAKE_EXPORT int ftrm_render(FtrmModule *, const FtrmFrame *, unsigned, int, int, char *, int) { return 1; }
// A readback entry point exists, but no Vulkan device was initialized.
FAKE_EXPORT int ftrm_draw_pixels(FtrmModule *, const FtrmFrame *, int, int, unsigned char *, int,
                                 char *error, int errorSize) {
    Report(error, errorSize, "the fake module has no device");
    return 0;
}
FAKE_EXPORT void ftrm_release(FtrmModule *) {}
FAKE_EXPORT void ftrm_destroy(FtrmModule *module) { delete module; }
FAKE_EXPORT int ftrm_car_state(FtrmModule *, FtrmCarState *) { return 0; }
// (no device: the window draws with its own, as with no module)
FAKE_EXPORT int ftrm_vulkan_instance_extensions(const char *const **names, int *count, unsigned int *apiVersion) {
    *names = nullptr;
    *count = 0;
    *apiVersion = 0u;
    return 0;
}
FAKE_EXPORT int ftrm_vulkan_open(void *, unsigned int, const char *const *, int, FtrmVulkanDevice *, char *error,
                                 int errorSize) {
    Report(error, errorSize, "the fake module has no device");
    return 0;
}
FAKE_EXPORT void ftrm_vulkan_lock_queue(void) {}
FAKE_EXPORT void ftrm_vulkan_unlock_queue(void) {}
FAKE_EXPORT FtrmImage *ftrm_image_create(int, int, unsigned long long *, char *error, int errorSize) {
    Report(error, errorSize, "the fake module has no device");
    return nullptr;
}
FAKE_EXPORT void ftrm_image_destroy(FtrmImage *) {}
FAKE_EXPORT int ftrm_draw_image(FtrmModule *, FtrmImage *, const FtrmFrame *, char *error, int errorSize) {
    Report(error, errorSize, "the fake module draws nothing");
    return 0;
}

FAKE_EXPORT int ftrm_export_video(const FtrmVideoSettings *settings, FtrmVideoProgress progress, void *user,
                                  const volatile int *cancel, char *error, int errorSize) {
    const char *mode = std::getenv("FTRM_FAKE");
    const std::string ending = mode != nullptr ? mode : "";
    const char *frameMs = std::getenv("FTRM_FAKE_FRAME_MS");
    const int pause = frameMs != nullptr ? std::atoi(frameMs) : 2;
    std::FILE *file = std::fopen(settings->outputPath, "wb");
    if (file == nullptr) {
        Report(error, errorSize, "the video file could not be created");
        return 0;
    }
    if (ending == "initializing") {
        // Only this disposable helper is delayed; no GPU or encoder is involved.
        if (const char *ready = std::getenv("FTRM_TEST_READY")) {
            if (auto *marker = std::fopen(ready,"wb")) std::fclose(marker);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5500));
    }
    const int count = 30;
    Box(file, "ftyp", 16);
    std::fwrite("isom\0\0\0\0", 1, 8, file);
    Box(file, "mdat", 8u + 16u * count);
    for (int frame = 0; frame < count; ++frame) {
        if (cancel != nullptr && *cancel != 0) {
            std::fclose(file);
            std::remove(settings->outputPath);
            Report(error, errorSize, "the export was stopped");
            return 0;
        }
        if (ending == "crash-during" && frame == count / 2) {
            std::fflush(file);
            std::abort();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(pause));
        unsigned char data[16] = {};
        std::memcpy(data, &frame, sizeof frame);
        std::fwrite(data, 1, sizeof data, file);
        if (progress != nullptr) progress(user, frame + 1, count);
    }
    Box(file, "moov", 8);
    std::fclose(file);
    if (ending == "crash-after") std::abort();
    return 1;
}
