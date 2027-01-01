// A render module for tests (render_module_api.h): draws nothing, and its
// video export writes a small MP4-shaped file (ftyp, mdat, moov boxes) frame
// by frame. FTRM_FAKE picks how the export ends:
//   (unset)       returns 1
//   crash-after   the file whole, then a crash before returning
//   crash-during  a crash halfway, the file cut short
//   no-vulkan     fails at once as the real module does without a Vulkan device
// FTRM_FAKE_FRAME_MS: time per frame (default 2 ms).
// FTRM_FAKE_PREPARE_MS: how long a map takes to load (default 0), for the
// view and for a flat map; a map whose name holds "slow" takes that long, any
// other none.
// A flat map whose name holds "moves" is two triangles, the second of a block
// that is as many metres along X as the race time has seconds (as the clock,
// when the recording's is known), and turned a quarter around Y.
// ftrm_fake_count: what was made so far, for the tests that load it.
#include "viewer/render_module_api.h"

#include <atomic>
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
struct FtrmFlatMap {
    bool moves = false;
    bool sea = false, roofs = false;   // a sea with two roofs over it; the roofs alone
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

std::atomic<int> gCreated{0}, gLive{0}, gUploaded{0}, gImagesTried{0}, gFlatMaps{0};

void Prepare(const char *map) {
    const char *ms = std::getenv("FTRM_FAKE_PREPARE_MS");
    if (ms != nullptr && map != nullptr && std::strstr(map, "slow") != nullptr)
        std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(ms)));
}

}  // namespace

// Draws through ftrm_render, into the host's framebuffer: version 2.
FAKE_EXPORT int ftrm_api_version(void) { return FTRM_API_VERSION; }
FAKE_EXPORT const char *ftrm_mode_label(void) { return "Fake"; }
FAKE_EXPORT int ftrm_fake_count(const char *what) {
    const std::string name = what;
    if (name == "created") return gCreated;
    if (name == "live") return gLive;
    if (name == "uploaded") return gUploaded;
    if (name == "images") return gImagesTried;
    return name == "flat" ? gFlatMaps.load() : -1;
}
FAKE_EXPORT FtrmModule *ftrm_create(const char *, const char *, char *, int) {
    ++gCreated;
    ++gLive;
    return new FtrmModule;
}
FAKE_EXPORT int ftrm_prepare(FtrmModule *, const char *map, int, char *, int) {
    Prepare(map);
    return 1;
}
FAKE_EXPORT int ftrm_upload(FtrmModule *, char *, int) {
    ++gUploaded;
    return 1;
}
FAKE_EXPORT void ftrm_set_controls(FtrmModule *, const FtrmControl *, int) {}
FAKE_EXPORT int ftrm_render(FtrmModule *, const FtrmFrame *, unsigned, int, int, char *, int) { return 1; }
// A readback entry point exists, but no Vulkan device was initialized.
FAKE_EXPORT int ftrm_draw_pixels(FtrmModule *, const FtrmFrame *, int, int, unsigned char *, int,
                                 char *error, int errorSize) {
    Report(error, errorSize, "the fake module has no device");
    return 0;
}
FAKE_EXPORT void ftrm_release(FtrmModule *) {}
FAKE_EXPORT void ftrm_destroy(FtrmModule *module) {
    --gLive;
    delete module;
}
FAKE_EXPORT FtrmFlatMap *ftrm_flat_map_create(const char *, const char *map, char *, int) {
    Prepare(map);
    ++gFlatMaps;
    const auto named = [map](const char *name) { return std::string(map).find(name) != std::string::npos; };
    return new FtrmFlatMap{named("moves"), named("sea"), named("roofs")};
}
FAKE_EXPORT int ftrm_flat_map_mesh_count(const FtrmFlatMap *map) { return map->moves ? 2 : map->sea || map->roofs ? 1 : 0; }
FAKE_EXPORT int ftrm_flat_map_mesh(const FtrmFlatMap *map, int, const FtrmFlatVertex **vertices, int *count, int *flags) {
    static const FtrmFlatVertex triangle[3] = {{{0, 0, 0}, {0, 1, 0}, {90, 90, 90, 255}},
                                               {{0, 0, 1}, {0, 1, 0}, {90, 90, 90, 255}},
                                               {{1, 0, 0}, {0, 1, 0}, {90, 90, 90, 255}}};
#define FLAT(y, size) {{0, y, 0}, {0, 1, 0}, {90, 90, 200, 90}}, {{0, y, size}, {0, 1, 0}, {90, 90, 200, 90}}, \
                      {{size, y, 0}, {0, 1, 0}, {90, 90, 200, 90}}
    static const FtrmFlatVertex water[9] = {FLAT(31, 4), FLAT(40.5f, 4), FLAT(17, 1000)};
#undef FLAT
    if (map->sea || map->roofs) {
        *vertices = water;
        *count = map->sea ? 9 : 6;
        *flags = FTRM_FLAT_TRANSLUCENT;
        return 1;
    }
    *vertices = triangle;
    *count = 3;
    *flags = 0;
    return map->moves ? 1 : 0;
}
FAKE_EXPORT int ftrm_flat_map_mesh_motion(const FtrmFlatMap *map, int index) { return map->moves ? index : 0; }
FAKE_EXPORT int ftrm_flat_map_motion(const FtrmFlatMap *map, int motion, int raceTimeMs, const FtrmRecordedFrames *frames,
                                     float transform[12]) {
    if (!map->moves || motion != 1) return 0;
    const float moved = static_cast<float>(raceTimeMs +
            (frames != nullptr && frames->clockKnown ? static_cast<int>(frames->clockAtStartMs) : 0)) / 1000.0f;
    const float at[12] = {0, 0, -1, 0, 1, 0, 1, 0, 0, moved, 0, 0};
    std::memcpy(transform, at, sizeof at);
    return 1;
}
FAKE_EXPORT void ftrm_flat_map_destroy(FtrmFlatMap *map) { delete map; }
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
    ++gImagesTried;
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
    if (ending == "no-vulkan") {
        std::fclose(file);
        std::remove(settings->outputPath);
        Report(error, errorSize, "no usable Vulkan device: Create Vulkan instance failed (VkResult -9)");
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
