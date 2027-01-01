// ForeverTAS render module: the game's look for the ForeverTAS race view.
//
// ForeverTAS loads this library at run time when a release ships it (see
// render_module_api.h). In the race view it draws the loaded map with
// ForeverViewer's Vulkan renderer from the race view's camera, and the
// selected run's car as the game shows it: an exact copy of the run is
// simulated here and kept at the race view's time. Frames are drawn on the
// module's own Vulkan device into images whose memory the race view's
// OpenGL context imports, so they reach it without copies. It also renders
// a run to an MP4 file, as a game replay.
//
// Everything goes through ForeverViewer's C interface (render.h, and
// render_race.h for the race).

#include "render_module_api.h"
#include "video_writer.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <foreverviewer/render.h>
#include <foreverviewer/render_race.h>

#if defined(_WIN32)
#define FTRM_EXPORT extern "C" __declspec(dllexport)
#else
#define FTRM_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace {

constexpr std::uint32_t TickMs = 10u;
// The race starts this long after the countdown begins.
constexpr double CountdownMs = 2600.0;
// A snapshot every this many ticks makes seeking back cheap.
constexpr std::uint32_t SnapshotTicks = 10u;

void Report(char *error, int errorSize, const std::string &message) {
    if (error == nullptr || errorSize <= 0) return;
    const std::size_t count =
            std::min(message.size(), static_cast<std::size_t>(errorSize - 1));
    std::memcpy(error, message.data(), count);
    error[count] = '\0';
}

std::string PlainOpenError(std::string message) {
    if (message.find("display config") != std::string::npos) {
        return "The In-game view needs TrackMania's display settings: start "
               "TrackMania once, then try again.";
    }
    return message;
}

// What the last failed fvr_* call said.
std::string LastError(const char *fallback) {
    const char *text = fvr_last_error();
    return PlainOpenError(text != nullptr && *text != '\0' ? text : fallback);
}

bool ReadFile(const std::filesystem::path &path,
              std::vector<std::uint8_t> *bytes) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    bytes->assign(std::istreambuf_iterator<char>(file), {});
    return !bytes->empty();
}

// The track of a Challenge.Gbx, or the one a Replay.Gbx carries.
bool ReadChallenge(fvr_context context, const std::string &path,
                   std::vector<std::uint8_t> *challenge, std::string *error) {
    std::vector<std::uint8_t> bytes;
    if (!ReadFile(std::filesystem::u8path(path), &bytes)) {
        *error = "the map file could not be read";
        return false;
    }
    fvr_replay replay = nullptr;
    if (fvr_replay_read(context, bytes.data(), bytes.size(), &replay) == FVR_OK) {
        const void *embedded = nullptr;
        std::size_t size = 0u;
        if (fvr_replay_get_challenge(replay, &embedded, &size) == FVR_OK) {
            const auto *begin = static_cast<const std::uint8_t *>(embedded);
            challenge->assign(begin, begin + size);
        }
        fvr_replay_destroy(replay);
        if (!challenge->empty()) return true;
    }
    *challenge = std::move(bytes);
    return true;
}

std::vector<fvr_control_event> ToControls(const FtrmControl *controls, int count) {
    std::vector<fvr_control_event> events;
    events.reserve(count > 0 ? static_cast<std::size_t>(count) : 0u);
    for (int index = 0; index < count; ++index) {
        const FtrmControl &control = controls[index];
        if (control.timeMs < 0 || control.timeMs % static_cast<int>(TickMs) != 0) {
            continue;
        }
        fvr_control_event event{};
        event.size = sizeof event;
        event.time_ms = control.timeMs;
        event.value = control.value;
        switch (control.control) {
        case FTRM_ACCELERATE: event.control = FVR_CONTROL_ACCELERATE; break;
        case FTRM_BRAKE: event.control = FVR_CONTROL_BRAKE; break;
        case FTRM_STEER_LEFT: event.control = FVR_CONTROL_STEER_LEFT; break;
        case FTRM_STEER_RIGHT: event.control = FVR_CONTROL_STEER_RIGHT; break;
        case FTRM_STEER: event.control = FVR_CONTROL_STEER; break;
        case FTRM_GAS: event.control = FVR_CONTROL_GAS; break;
        case FTRM_RESPAWN: event.control = FVR_CONTROL_RESPAWN; break;
        case FTRM_HORN: event.control = FVR_CONTROL_HORN; break;
        case FTRM_TMUNLIMITER_KEY1: event.control = FVR_CONTROL_TMUNLIMITER_KEY1; break;
        case FTRM_TMUNLIMITER_KEY2: event.control = FVR_CONTROL_TMUNLIMITER_KEY2; break;
        default: continue;
        }
        if (event.control != FVR_CONTROL_STEER && event.control != FVR_CONTROL_GAS) {
            event.value = event.value != 0 ? 1 : 0;
        } else {
            event.value = std::clamp(event.value, -65536, 65536);
        }
        events.push_back(event);
    }
    return events;
}

// The earliest race time two control timelines differ at; -1 when equal.
std::int64_t FirstDifference(const std::vector<fvr_control_event> &a,
                             const std::vector<fvr_control_event> &b) {
    const std::size_t count = std::min(a.size(), b.size());
    for (std::size_t index = 0; index < count; ++index) {
        if (a[index].time_ms != b[index].time_ms ||
            a[index].control != b[index].control ||
            a[index].value != b[index].value) {
            return std::min(a[index].time_ms, b[index].time_ms);
        }
    }
    if (a.size() == b.size()) return -1;
    return a.size() > count ? a[count].time_ms : b[count].time_ms;
}

// A race kept at whatever time the host shows: snapshots every few ticks
// make going back cheap; going forward steps the simulation.
class RaceClock {
public:
    explicit RaceClock(fvr_race race) : race_(race) {}
    ~RaceClock() { DropSnapshots(0u); }
    RaceClock(const RaceClock &) = delete;
    RaceClock &operator=(const RaceClock &) = delete;

    bool Start(std::string *error) {
        fvr_snapshot start = nullptr;
        if (fvr_race_save(race_, &start) != FVR_OK) {
            *error = LastError("the race could not be saved");
            return false;
        }
        snapshots_.push_back(start);
        return true;
    }

    // Keeps every snapshot from before the first change.
    bool SetControls(std::vector<fvr_control_event> controls, std::string *error) {
        const std::int64_t changedMs = FirstDifference(controls_, controls);
        if (changedMs < 0) return true;
        // Snapshots well before the change stay valid.
        std::size_t keep = 1u;
        while (keep < snapshots_.size() &&
               static_cast<std::int64_t>(keep) * SnapshotTicks * TickMs + TickMs <
                       changedMs) {
            ++keep;
        }
        DropSnapshots(keep);
        // The race takes changes only from its current tick on: a change
        // at or before it goes back to the last snapshot before the change
        // first (the inputs up to there are the same).
        if (static_cast<std::int64_t>(tick_) * TickMs + TickMs >= changedMs) {
            // A change at or after the last tick drawn (driving: the newest
            // input) leaves what was drawn as it was: the race is stepped
            // again to where it was, cameras and effects go on (a rewind's).
            const bool unseen = static_cast<std::int64_t>(tick_) * TickMs <= changedMs;
            if (fvr_race_restore(race_, snapshots_.back()) != FVR_OK) {
                *error = LastError("the race could not be restored");
                return false;
            }
            tick_ = static_cast<std::uint32_t>(keep - 1u) * SnapshotTicks;
            stepped_ = 0u;
            if (unseen) restepped_ = true;
            else jumped_ = true;
        }
        if (fvr_race_set_controls(race_, controls.data(),
                                  static_cast<std::uint32_t>(controls.size())) != FVR_OK) {
            *error = LastError("the run's controls were refused");
            return false;
        }
        // (Kept only once taken: a refused change is tried again.)
        controls_ = std::move(controls);
        return true;
    }

    // Brings the race to tick; true when it moved back.
    bool SeekTo(std::uint32_t tick, std::string *error, bool *movedBack) {
        *movedBack = tick < tick_;
        // The car is drawn between the two ticks before the one shown, so
        // those must have been stepped, not just restored: a restore lands
        // at least HistoryTicks before the tick (else the car would stand
        // at the snapshot for a frame or two, then jump).
        const bool shortHistory = tick >= HistoryTicks &&
                stepped_ + (tick - std::min(tick, tick_)) < HistoryTicks;
        if (tick < tick_ || shortHistory) {
            const std::uint32_t from = tick >= HistoryTicks ? tick - HistoryTicks : 0u;
            const std::size_t index = std::min<std::size_t>(
                    from / SnapshotTicks, snapshots_.size() - 1u);
            if (fvr_race_restore(race_, snapshots_[index]) != FVR_OK) {
                *error = LastError("the race could not be restored");
                return false;
            }
            tick_ = static_cast<std::uint32_t>(index) * SnapshotTicks;
            stepped_ = 0u;
        }
        while (tick_ < tick) {
            if (fvr_race_step(race_, 1u) != FVR_OK) {
                *error = LastError("the race could not be stepped");
                return false;
            }
            ++tick_;
            if (stepped_ < HistoryTicks) ++stepped_;
            if (tick_ % SnapshotTicks == 0u &&
                snapshots_.size() == tick_ / SnapshotTicks) {
                fvr_snapshot snapshot = nullptr;
                if (fvr_race_save(race_, &snapshot) != FVR_OK) {
                    *error = LastError("the race could not be saved");
                    return false;
                }
                snapshots_.push_back(snapshot);
            }
        }
        return true;
    }

    bool TakeJumped() {
        const bool jumped = jumped_;
        jumped_ = false;
        return jumped;
    }

    // Stepped again after a change nothing drawn depended on (SetControls).
    bool TakeRestepped() {
        const bool restepped = restepped_;
        restepped_ = false;
        return restepped;
    }

private:
    void DropSnapshots(std::size_t keep) {
        while (snapshots_.size() > keep) {
            fvr_snapshot_destroy(snapshots_.back());
            snapshots_.pop_back();
        }
    }

    fvr_race race_;
    std::vector<fvr_control_event> controls_;
    std::vector<fvr_snapshot> snapshots_;
    static constexpr std::uint32_t HistoryTicks = 2u;
    std::uint32_t tick_ = 0u;
    // Ticks stepped since the last restore, up to HistoryTicks.
    std::uint32_t stepped_ = 0u;
    bool jumped_ = true;
    bool restepped_ = false;
};

// The race tick to show and how far towards it, for a time in ms: the
// renderer blends from the previous tick to the current one.
void TickFor(double raceMs, std::uint32_t *tick, float *blend) {
    raceMs = std::max(0.0, raceMs);
    const double ticks = raceMs / TickMs;
    const double whole = std::floor(ticks);
    const double fraction = ticks - whole;
    if (fraction < 1e-6) {
        *tick = static_cast<std::uint32_t>(whole);
        *blend = 1.0f;
    } else {
        *tick = static_cast<std::uint32_t>(whole) + 1u;
        *blend = static_cast<float>(fraction);
    }
}

fvr_camera ToCamera(const FtrmCamera &camera) {
    fvr_camera view{};
    view.size = sizeof view;
    std::memcpy(view.position, camera.position, sizeof view.position);
    std::memcpy(view.target, camera.target, sizeof view.target);
    std::memcpy(view.up, camera.up, sizeof view.up);
    view.vertical_fov_degrees = camera.verticalFovDegrees;
    view.near_clip = camera.nearClip;
    view.far_clip = camera.farClip;
    return view;
}

// The renderer's frame threads assume they have the machine: a draw
// thread per core. Inside ForeverTAS, whose own threads want those cores
// too, two draw threads keep an even pace. Explicit settings win.
void UseHostedThreadDefaults() {
    static const bool once = [] {
        const unsigned hardware = std::thread::hardware_concurrency();
        const std::string drawThreads = hardware >= 6u ? "2" : hardware >= 4u ? "1" : "0";
#if defined(_WIN32)
        if (std::getenv("FOREVERVIEWER_DRAW_THREADS") == nullptr)
            _putenv_s("FOREVERVIEWER_DRAW_THREADS", drawThreads.c_str());
#else
        setenv("FOREVERVIEWER_DRAW_THREADS", drawThreads.c_str(), 0);
#endif
        return true;
    }();
    static_cast<void>(once);
}

bool IsZero(const unsigned char uuid[VK_UUID_SIZE]) {
    for (int index = 0; index < VK_UUID_SIZE; ++index) {
        if (uuid[index] != 0u) return false;
    }
    return true;
}

// The physical device with these UUIDs (an OpenGL context's
// GL_DEVICE_UUID_EXT and GL_DRIVER_UUID_EXT), as fvr_context_desc takes it:
// its index plus one, or 0 when none matches.
std::uint32_t DeviceWithUuids(VkInstance instance, const unsigned char deviceUuid[VK_UUID_SIZE],
                              const unsigned char driverUuid[VK_UUID_SIZE],
                              VkPhysicalDevice *physical) {
    std::uint32_t count = 0u;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    for (std::uint32_t index = 0u; index < count; ++index) {
        VkPhysicalDeviceIDProperties ids{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        properties.pNext = &ids;
        vkGetPhysicalDeviceProperties2(devices[index], &properties);
        if (std::memcmp(ids.deviceUUID, deviceUuid, VK_UUID_SIZE) == 0 &&
            std::memcmp(ids.driverUUID, driverUuid, VK_UUID_SIZE) == 0) {
            if (physical != nullptr) *physical = devices[index];
            return index + 1u;
        }
    }
    return 0u;
}

// The Vulkan version the kept device's instance is made for.
std::uint32_t KeptApiVersion() {
    std::uint32_t loader = VK_API_VERSION_1_2;
    vkEnumerateInstanceVersion(&loader);
    return loader >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_2;
}

// An instance with the extensions the library needs of a host's.
VkInstance CreateInstance() {
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = KeptApiVersion();
    fvr_vulkan_requirements requirements = FVR_INIT(fvr_vulkan_requirements);
    requirements.api_version = application.apiVersion;
    const bool known = fvr_vulkan_requirements_get(nullptr, &requirements) == FVR_OK;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
    if (known) {
        info.enabledExtensionCount = requirements.instance_extension_count;
        info.ppEnabledExtensionNames = requirements.instance_extensions;
    }
    VkInstance instance = VK_NULL_HANDLE;
    if (vkCreateInstance(&info, nullptr, &instance) != VK_SUCCESS) {
        // (an instance without them still serves the GPU's matching)
        info.enabledExtensionCount = 0u;
        info.ppEnabledExtensionNames = nullptr;
        if (vkCreateInstance(&info, nullptr, &instance) != VK_SUCCESS) return VK_NULL_HANDLE;
    }
    return instance;
}


// The device ftrm_open_device keeps for the run: OpenGL contexts created
// after it share semaphores with Vulkan (NVIDIA's do not otherwise). Never
// freed; the process ends with it.
struct KeptDevice {
    VkInstance instance = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    // fvr_context_desc::physical_device of its GPU; 0: none kept.
    std::uint32_t physicalDevice = 0u;
    // How frames are shared (ftrm_use_gpu): FTRM_HANDLE_*, 0: the platform's.
    int handleType = 0;
    // Made with all the library needs (fvr_vulkan_requirements): every
    // module's context draws on it (fvr_host_vulkan), so loading or letting
    // go of a map never makes or destroys a device (some drivers crashed
    // destroying one while the next map's was made). Otherwise each context
    // makes its own.
    bool shared = false;
    fvr_host_vulkan host{};
    // (recursive: a host may hold it for a whole frame, and the module's
    // draws on that thread take it again)
    std::recursive_mutex queueLock;
    // ftrm_vulkan_open: the instance is the host's (its window draws on the
    // device too).
    bool hostInstance = false;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    // What ftrm_vulkan_open made it with, for ftrm_vulkan_reopen.
    std::vector<std::string> hostExtensions;
    std::uint32_t apiVersion = 0u;
    // Devices lost and replaced (ftrm_vulkan_reopen): what was made on them
    // still lets go of its part; never destroyed.
    std::vector<VkDevice> lost;
};

KeptDevice &Kept() {
    static KeptDevice kept;
    return kept;
}

void LockKeptQueue(void *user) { static_cast<std::recursive_mutex *>(user)->lock(); }
void UnlockKeptQueue(void *user) { static_cast<std::recursive_mutex *>(user)->unlock(); }

// The kept device on physical (index: fvr_context_desc::physical_device),
// made for the library to draw on when it can be, else a bare one.
VkDevice MakeKeptDevice(VkInstance instance, VkPhysicalDevice physical, std::uint32_t index,
                        const std::vector<const char *> &hostExtensions = {}, std::uint32_t apiVersion = 0u) {
    KeptDevice &kept = Kept();
    const float priority = 1.0f;
    std::uint32_t familyCount = 0u;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &familyCount, families.data());
    std::uint32_t family = 0u;
    for (std::uint32_t candidate = 0u; candidate < familyCount; ++candidate) {
        const VkQueueFlags wanted = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
        if ((families[candidate].queueFlags & wanted) == wanted) {
            family = candidate;
            break;
        }
    }
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = family;
    queue.queueCount = 1u;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1u;
    info.pQueueCreateInfos = &queue;
    VkDevice device = VK_NULL_HANDLE;
    fvr_vulkan_requirements requirements = FVR_INIT(fvr_vulkan_requirements);
    requirements.api_version = apiVersion != 0u ? apiVersion : KeptApiVersion();
    if ((!hostExtensions.empty() || std::getenv("FOREVERTAS_MODULE_OWN_DEVICES") == nullptr) &&
        fvr_vulkan_requirements_get(physical, &requirements) == FVR_OK) {
        std::vector<const char *> extensions(requirements.device_extensions,
                                             requirements.device_extensions + requirements.device_extension_count);
        for (const char *name : hostExtensions) {
            if (std::none_of(extensions.begin(), extensions.end(),
                             [name](const char *have) { return std::strcmp(have, name) == 0; })) {
                extensions.push_back(name);
            }
        }
        VkDeviceCreateInfo full = info;
        full.pNext = requirements.features_chain;
        full.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
        full.ppEnabledExtensionNames = extensions.data();
        if (vkCreateDevice(physical, &full, nullptr, &device) == VK_SUCCESS) {
            kept.shared = true;
            kept.host = FVR_INIT(fvr_host_vulkan);
            kept.host.instance = instance;
            kept.host.physical_device = physical;
            kept.host.device = device;
            kept.host.queue_family = family;
            kept.host.queue_index = 0u;
            kept.host.get_instance_proc_addr = reinterpret_cast<void *>(&vkGetInstanceProcAddr);
            kept.host.lock_queue = &LockKeptQueue;
            kept.host.unlock_queue = &UnlockKeptQueue;
            kept.host.queue_user = &kept.queueLock;
            kept.host.api_version = requirements.api_version;
            kept.physical = physical;
            return device;
        }
    }
    static_cast<void>(index);
    if (!hostExtensions.empty()) return VK_NULL_HANDLE;   // (a host's window needs the library's device)
    if (vkCreateDevice(physical, &info, nullptr, &device) != VK_SUCCESS) return VK_NULL_HANDLE;
    return device;
}

// ftrm_allow_float64's: whether the contexts made from now on may compute in
// binary64 on the GPU.
std::atomic<bool> &Float64Allowed() {
    static std::atomic<bool> allowed{true};
    return allowed;
}

fvr_context CreateContext(const std::string &packs, const std::string &cache,
                          std::uint32_t physicalDevice, std::string *error, bool videoEncode = false) {
    fvr_context_desc desc = FVR_INIT(fvr_context_desc);
    if (videoEncode) desc.flags |= FVR_CONTEXT_VIDEO_ENCODE;
    if (!Float64Allowed().load()) desc.flags |= FVR_CONTEXT_NO_FLOAT64;
    desc.packs_directory = packs.c_str();
    desc.cache_directory = cache.empty() ? nullptr : cache.c_str();
    desc.physical_device = physicalDevice;
    // the device kept for the run, when the library can draw on it
    // (a video export makes its own, with the GPU's video encoder); read
    // under the queue lock (ftrm_vulkan_reopen replaces it)
    fvr_host_vulkan host = FVR_INIT(fvr_host_vulkan);
    {
        std::lock_guard<std::recursive_mutex> lock(Kept().queueLock);
        if (Kept().shared && physicalDevice == Kept().physicalDevice && !videoEncode) {
            host = Kept().host;
            desc.host_vulkan = &host;
        }
    }
    if (std::getenv("FOREVERVIEWER_VK_VALIDATION") != nullptr) {
        desc.flags |= FVR_CONTEXT_VALIDATION;
    }
    fvr_context context = nullptr;
    if (fvr_context_create(&desc, &context) != FVR_OK) {
        *error = LastError("the renderer failed to start");
        return nullptr;
    }
    return context;
}

bool KnownWorld(int world) {
    return world >= FTRM_WORLD_GAME && world <= FTRM_WORLD_MAP_SIZE;
}

// FtrmRecordedFrames, kept.
struct RecordedFrames {
    bool known = false;
    bool clockKnown = false;
    std::uint32_t clockAtStartMs = 0u;
    std::vector<std::uint8_t> clipStartDelays;
    std::vector<std::int32_t> ticksWithoutFrame;
    std::vector<std::int32_t> ticksWithMoreFrames;
    bool bodyAsOnGround = false;
    std::vector<std::uint16_t> scriptDraws;
    std::vector<std::uint32_t> scriptStart;
    std::uint32_t startLine = 0u;
    std::vector<std::int32_t> countdownKeys;
    std::uint32_t countdownMs = 0u;

    explicit RecordedFrames(const FtrmRecordedFrames *frames = nullptr) {
        if (frames == nullptr) return;
        known = true;
        clockKnown = frames->clockKnown != 0;
        clockAtStartMs = frames->clockAtStartMs;
        if (frames->clipStartDelays != nullptr && frames->clipStartDelayCount > 0) {
            clipStartDelays.assign(frames->clipStartDelays, frames->clipStartDelays + frames->clipStartDelayCount);
        }
        if (frames->ticksWithoutFrame != nullptr && frames->tickWithoutFrameCount > 0) {
            ticksWithoutFrame.assign(frames->ticksWithoutFrame,
                                     frames->ticksWithoutFrame + frames->tickWithoutFrameCount);
        }
        if (frames->ticksWithMoreFrames != nullptr && frames->tickWithMoreFramesCount > 0) {
            ticksWithMoreFrames.assign(frames->ticksWithMoreFrames,
                                       frames->ticksWithMoreFrames + frames->tickWithMoreFramesCount);
        }
        bodyAsOnGround = frames->bodyAsOnGround != 0;
        if (frames->scriptDraws != nullptr && frames->scriptDrawCount > 0) {
            scriptDraws.assign(frames->scriptDraws, frames->scriptDraws + frames->scriptDrawCount);
        }
        if (frames->scriptStart != nullptr && frames->scriptStartCount > 0) {
            scriptStart.assign(frames->scriptStart, frames->scriptStart + frames->scriptStartCount);
        }
        startLine = frames->startLine;
        countdownMs = frames->countdownMs;
        if (frames->countdownKeys != nullptr && frames->countdownKeyCount > 0) {
            countdownKeys.assign(frames->countdownKeys, frames->countdownKeys + 3 * frames->countdownKeyCount);
        }
    }

    // (points into this)
    fvr_recorded_frames Desc() const {
        fvr_recorded_frames desc = FVR_INIT(fvr_recorded_frames);
        desc.clock_known = clockKnown ? 1u : 0u;
        desc.clock_at_start_ms = clockAtStartMs;
        desc.clip_start_delays = clipStartDelays.data();
        desc.clip_start_delay_count = static_cast<std::uint32_t>(clipStartDelays.size());
        desc.ticks_without_frame = ticksWithoutFrame.data();
        desc.tick_without_frame_count = static_cast<std::uint32_t>(ticksWithoutFrame.size());
        desc.ticks_with_more_frames = ticksWithMoreFrames.data();
        desc.tick_with_more_frames_count = static_cast<std::uint32_t>(ticksWithMoreFrames.size());
        desc.body_as_on_ground = bodyAsOnGround ? 1u : 0u;
        desc.script_draws = scriptDraws.data();
        desc.script_draw_count = static_cast<std::uint32_t>(scriptDraws.size());
        desc.script_start = scriptStart.data();
        desc.script_start_count = static_cast<std::uint32_t>(scriptStart.size());
        desc.start_line = startLine;
        desc.countdown_keys = countdownKeys.data();
        desc.countdown_key_count = static_cast<std::uint32_t>(countdownKeys.size() / 3u);
        desc.countdown_ms = countdownMs;
        return desc;
    }
};

fvr_race CreateRace(fvr_context context, const std::vector<std::uint8_t> &challenge, int world,
                    const RecordedFrames &recorded, std::string *error) {
    fvr_map_desc map = FVR_INIT(fvr_map_desc);
    const fvr_recorded_frames frames = recorded.Desc();
    if (recorded.known) map.recorded_frames = &frames;
    if (world == FTRM_WORLD_TMUNLIMITER) map.flags |= FVR_SCENE_TMUNLIMITER_MAP;
    if (world == FTRM_WORLD_TMUNLIMITER_1302) map.flags |= FVR_SCENE_TMUNLIMITER_1302_MAP;
    if (world == FTRM_WORLD_TMUNLIMITER_13) map.flags |= FVR_SCENE_TMUNLIMITER_13_MAP;
    if (world == FTRM_WORLD_TMUNLIMITER_20) map.flags |= FVR_SCENE_TMUNLIMITER_20_MAP;
    if (world == FTRM_WORLD_MAP_SIZE) map.flags |= FVR_SCENE_MAP_SIZE;
    map.bytes = challenge.data();
    map.byte_count = challenge.size();
    fvr_race race = nullptr;
    if (fvr_race_create(context, &map, &race) != FVR_OK) {
        *error = LastError("the map failed to load");
        return nullptr;
    }
    return race;
}

}  // namespace

struct FtrmModule {
    std::string packs;
    std::string cache;
    // fvr_context_desc::physical_device; 0: the library's pick.
    std::uint32_t physicalDevice = 0u;
    fvr_context context = nullptr;
    fvr_race race = nullptr;
    std::unique_ptr<RaceClock> clock;
    // The shared frames.
    fvr_target frames = nullptr;
    // ftrm_draw_pixels' frame, read back to memory.
    fvr_target pixels = nullptr;
    // The host's images this module has drawn into (each with its target).
    std::vector<FtrmImage *> wrapped;
    std::uint32_t pixelsWidth = 0u, pixelsHeight = 0u;
    bool uploaded = false;
    std::vector<fvr_control_event> pendingControls;
    bool controlsPending = false;
    // The car's skin (ftrm_set_vehicle_skin), kept for maps prepared later.
    std::string vehicleSkin;
    std::atomic_bool trackWireframe{false};
    // The wire it shows (ftrm_set_track_wire), kept for a race made again.
    struct WirePart {
        unsigned int motion = 0u;
        std::vector<float> points;
        std::vector<std::uint32_t> lines;
    };
    std::vector<WirePart> trackWire;
    // What ftrm_device_notice last said.
    std::string notice;
    // The map prepared and the controls the clock runs, to start again
    // after a lost device; when that last happened.
    std::string mapPath;
    std::vector<fvr_control_event> controls;
    // FTRM_WORLD_*: the world maps are built as (ftrm_set_map_world).
    int mapWorld = FTRM_WORLD_GAME;
    // When the frames of the runs shown were drawn (ftrm_set_recorded_frames).
    RecordedFrames recordedFrames;
    std::optional<std::chrono::steady_clock::time_point> recovered;
    // The last drawn race time (NaN: none yet); countdown times are negative.
    double previousRaceMs = std::numeric_limits<double>::quiet_NaN();
    // The last frame drawn, for ftrm_car_state.
    FtrmCarState carState{};
    int controlCount = 0;

    // Frees the race, its frames and the device.
    // Lets go of the targets on the host's images (their context goes).
    void ReleaseImages();
    void Release() {
        ReleaseImages();
        if (frames != nullptr) fvr_target_destroy(frames);
        frames = nullptr;
        if (pixels != nullptr) fvr_target_destroy(pixels);
        pixels = nullptr;
        pixelsWidth = pixelsHeight = 0u;
        clock.reset();
        if (race != nullptr) fvr_race_destroy(race);
        race = nullptr;
        if (context != nullptr) fvr_context_destroy(context);
        context = nullptr;
        uploaded = false;
    }
};

// A host's frame image (ftrm_image_create): its memory, and the target of
// the module that drew into it last.
struct FtrmImage {
    // the device it was made on (the kept one then)
    VkDevice device = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    std::uint32_t width = 0u, height = 0u;
    FtrmModule *module = nullptr;
    fvr_target target = nullptr;
};

void FtrmModule::ReleaseImages() {
    for (FtrmImage *image : wrapped) {
        if (image->target != nullptr) fvr_target_destroy(image->target);
        image->target = nullptr;
        image->module = nullptr;
    }
    wrapped.clear();
}

FTRM_EXPORT int ftrm_api_version(void) { return FTRM_API_VERSION; }

FTRM_EXPORT const char *ftrm_mode_label(void) { return "In-game"; }

FTRM_EXPORT FtrmModule *ftrm_create(const char *packsDirectory,
                                    const char *cacheDirectory, char *error,
                                    int errorSize) {
    UseHostedThreadDefaults();
    if (packsDirectory == nullptr || *packsDirectory == '\0') {
        Report(error, errorSize, "no Packs directory");
        return nullptr;
    }
    try {
        auto module = std::make_unique<FtrmModule>();
        module->physicalDevice = Kept().physicalDevice;
        module->packs = packsDirectory;
        module->cache = cacheDirectory ? cacheDirectory : "";
        if (!module->cache.empty()) {
            std::error_code ignored;
            std::filesystem::create_directories(
                    std::filesystem::u8path(module->cache), ignored);
        }
        return module.release();
    } catch (const std::exception &exception) {
        Report(error, errorSize, exception.what());
    }
    return nullptr;
}

FTRM_EXPORT int ftrm_open_device(const unsigned char deviceUuid[16],
                                 const unsigned char driverUuid[16]) {
    KeptDevice &kept = Kept();
    if (kept.device != VK_NULL_HANDLE) return 1;
    if (deviceUuid == nullptr || driverUuid == nullptr) return 0;
    VkInstance instance = CreateInstance();
    if (instance == VK_NULL_HANDLE) return 0;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    std::uint32_t index = 0u;
    if (!IsZero(deviceUuid)) index = DeviceWithUuids(instance, deviceUuid, driverUuid, &physical);
    if (index == 0u) {
        // The module's pick: the first GPU that is not a CPU.
        std::uint32_t count = 0u;
        vkEnumeratePhysicalDevices(instance, &count, nullptr);
        std::vector<VkPhysicalDevice> devices(count);
        vkEnumeratePhysicalDevices(instance, &count, devices.data());
        for (std::uint32_t candidate = 0u; candidate < count && index == 0u; ++candidate) {
            VkPhysicalDeviceProperties properties{};
            vkGetPhysicalDeviceProperties(devices[candidate], &properties);
            if (properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) {
                physical = devices[candidate];
                index = candidate + 1u;
            }
        }
    }
    if (index == 0u) {
        vkDestroyInstance(instance, nullptr);
        return 0;
    }
    VkDevice device = MakeKeptDevice(instance, physical, index);
    if (device == VK_NULL_HANDLE) {
        vkDestroyInstance(instance, nullptr);
        return 0;
    }
    kept.instance = instance;
    kept.device = device;
    kept.physicalDevice = index;
    return 1;
}

FTRM_EXPORT int ftrm_gpu_count(void) {
    return static_cast<int>(fvr_gpu_count());
}

FTRM_EXPORT int ftrm_gpu_info(int gpu, FtrmGpuInfo *info) {
    if (gpu <= 0 || info == nullptr) return 0;
    fvr_gpu_info value = FVR_INIT(fvr_gpu_info);
    if (fvr_gpu_get_info(static_cast<std::uint32_t>(gpu), &value) != FVR_OK) return 0;
    *info = FtrmGpuInfo{};
    std::memcpy(info->name, value.name, sizeof info->name);
    std::memcpy(info->deviceUuid, value.device_uuid, sizeof info->deviceUuid);
    std::memcpy(info->driverUuid, value.driver_uuid, sizeof info->driverUuid);
    std::memcpy(info->luid, value.device_luid, sizeof info->luid);
    info->luidValid = value.device_luid_valid != 0u ? 1 : 0;
    info->nodeMask = value.device_node_mask;
    info->software = value.software != 0u ? 1 : 0;
    return 1;
}

struct FtrmShareTest {
    fvr_share_test test = nullptr;
};

FTRM_EXPORT FtrmShareTest *ftrm_share_test(int gpu, int width, int height, const unsigned char rgba[4],
                                           int handleType, FtrmSharedFrames *frame, char *error,
                                           int errorSize) {
    if (gpu <= 0 || width <= 0 || height <= 0 || rgba == nullptr || frame == nullptr) {
        Report(error, errorSize, "the test frame's settings are invalid");
        return nullptr;
    }
    UseHostedThreadDefaults();
    fvr_share_test_desc desc = FVR_INIT(fvr_share_test_desc);
    desc.physical_device = static_cast<std::uint32_t>(gpu);
    desc.width = static_cast<std::uint32_t>(width);
    desc.height = static_cast<std::uint32_t>(height);
    std::memcpy(desc.rgba, rgba, 4u);
    desc.handle_type = static_cast<std::uint32_t>(handleType);
    fvr_shared_slot_handles handles = FVR_INIT(fvr_shared_slot_handles);
    auto test = std::make_unique<FtrmShareTest>();
    if (fvr_share_test_create(&desc, &test->test, &handles) != FVR_OK) {
        Report(error, errorSize, LastError("the test frame could not be made"));
        return nullptr;
    }
    *frame = FtrmSharedFrames{};
    frame->count = 1;
    frame->width = width;
    frame->height = height;
    frame->memorySize = handles.memory_size;
#if defined(_WIN32)
    frame->handleType = handleType != 0 ? handleType : FTRM_HANDLE_OPAQUE_WIN32;
    const auto handle = [](void *value) { return static_cast<long long>(reinterpret_cast<std::intptr_t>(value)); };
    frame->memory[0] = handle(handles.memory_win32);
    frame->ready[0] = handle(handles.ready_win32);
    frame->released[0] = handle(handles.released_win32);
#else
    frame->handleType = FTRM_HANDLE_OPAQUE_FD;
    frame->memory[0] = handles.memory_fd;
    frame->ready[0] = handles.ready_fd;
    frame->released[0] = handles.released_fd;
#endif
    return test.release();
}

FTRM_EXPORT void ftrm_share_test_end(FtrmShareTest *test) {
    if (test == nullptr) return;
    fvr_share_test_destroy(test->test);
    delete test;
}

FTRM_EXPORT int ftrm_use_gpu(int gpu, int handleType) {
    KeptDevice &kept = Kept();
    if (kept.device != VK_NULL_HANDLE) return kept.physicalDevice == static_cast<std::uint32_t>(gpu) ? 1 : 0;
    kept.handleType = handleType;
    if (gpu <= 0) return 0;
    VkInstance instance = CreateInstance();
    if (instance == VK_NULL_HANDLE) return 0;
    std::uint32_t count = 0u;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    if (static_cast<std::uint32_t>(gpu) > count) {
        vkDestroyInstance(instance, nullptr);
        return 0;
    }
    VkDevice device = MakeKeptDevice(instance, devices[static_cast<std::uint32_t>(gpu) - 1u],
                                     static_cast<std::uint32_t>(gpu));
    if (device == VK_NULL_HANDLE) {
        vkDestroyInstance(instance, nullptr);
        return 0;
    }
    kept.instance = instance;
    kept.device = device;
    kept.physicalDevice = static_cast<std::uint32_t>(gpu);
    return 1;
}

FTRM_EXPORT int ftrm_select_device(FtrmModule *module,
                                   const unsigned char deviceUuid[16],
                                   const unsigned char driverUuid[16]) {
    if (module == nullptr || deviceUuid == nullptr || driverUuid == nullptr) return 0;
    VkInstance instance = CreateInstance();
    if (instance == VK_NULL_HANDLE) return 0;
    module->physicalDevice = DeviceWithUuids(instance, deviceUuid, driverUuid, nullptr);
    vkDestroyInstance(instance, nullptr);
    return module->physicalDevice != 0u ? 1 : 0;
}

namespace {

// The module's wire to its race (none: removed).
bool ApplyTrackWire(FtrmModule *module) {
    std::vector<fvr_track_wire> parts;
    parts.reserve(module->trackWire.size());
    for (const FtrmModule::WirePart &part : module->trackWire) {
        fvr_track_wire out = FVR_INIT(fvr_track_wire);
        out.motion = part.motion;
        out.points = part.points.data();
        out.point_count = static_cast<std::uint32_t>(part.points.size() / 7u);
        out.indices = part.lines.data();
        out.index_count = static_cast<std::uint32_t>(part.lines.size());
        parts.push_back(out);
    }
    return fvr_race_set_track_wire(module->race, parts.data(), static_cast<std::uint32_t>(parts.size())) == FVR_OK;
}

// Makes the module's device and loads the map on it (its upload and
// light-map bake too). False with *message on failure, the module released.
bool Prepare(FtrmModule *module, const std::string &mapPath, std::string *message) {
    try {
        module->Release();
        module->context = CreateContext(module->packs, module->cache, module->physicalDevice, message);
        if (module->context == nullptr) return false;
        std::vector<std::uint8_t> challenge;
        if (ReadChallenge(module->context, mapPath, &challenge, message)) {
            module->race = CreateRace(module->context, challenge, module->mapWorld, module->recordedFrames, message);
            if (module->race != nullptr && !module->vehicleSkin.empty() &&
                fvr_race_set_vehicle_skin(module->race, module->vehicleSkin.c_str()) != FVR_OK) {
                *message = LastError("the car's skin could not be loaded");
                fvr_race_destroy(module->race);
                module->race = nullptr;
            }
            if (module->race != nullptr && !module->trackWire.empty() && !ApplyTrackWire(module)) {
                *message = LastError("the track's wire could not be drawn");
                fvr_race_destroy(module->race);
                module->race = nullptr;
            }
            if (module->race != nullptr) {
                module->clock = std::make_unique<RaceClock>(module->race);
                if (module->clock->Start(message)) {
                    module->uploaded = true;
                    module->previousRaceMs = std::numeric_limits<double>::quiet_NaN();
                    module->mapPath = mapPath;
                    return true;
                }
            }
        }
    } catch (const std::exception &exception) {
        *message = exception.what();
    } catch (...) {
        *message = "the map failed to load";
    }
    module->Release();
    return false;
}

// After the device was lost: the device and the map made again, the
// controls run again, the shared frames dropped (FTRM_DRAW_FRAMES_REPLACED).
// Once a few seconds at most, so that a GPU that keeps failing is reported.
int Recover(FtrmModule *module, char *error, int errorSize) {
    const auto now = std::chrono::steady_clock::now();
    if (module->recovered && now - *module->recovered < std::chrono::seconds(5)) {
        Report(error, errorSize, "the GPU stopped responding again");
        return 0;
    }
    module->recovered = now;
    std::fprintf(stderr, "forevertas-render-module: the GPU device was lost; starting it again\n");
    std::vector<fvr_control_event> controls = module->controls;
    std::string message;
    if (!Prepare(module, module->mapPath, &message)) {
        Report(error, errorSize, "the GPU stopped responding: " + message);
        return 0;
    }
    module->pendingControls = std::move(controls);
    module->controlsPending = true;
    return FTRM_DRAW_FRAMES_REPLACED;
}

}  // namespace

FTRM_EXPORT int ftrm_set_map_world(FtrmModule *module, int world) {
    if (module == nullptr || !KnownWorld(world)) return 0;
    module->mapWorld = world;
    return 1;
}

FTRM_EXPORT void ftrm_set_recorded_frames(FtrmModule *module, const FtrmRecordedFrames *frames) {
    if (module != nullptr) module->recordedFrames = RecordedFrames(frames);
}

FTRM_EXPORT int ftrm_prepare(FtrmModule *module, const char *mapPath,
                             int useCurrentContext, char *error,
                             int errorSize) {
    static_cast<void>(useCurrentContext);
    if (module == nullptr || mapPath == nullptr) return 0;
    std::string message;
    module->trackWire.clear();   // (another map's)
    if (!Prepare(module, mapPath, &message)) {
        Report(error, errorSize, message);
        return 0;
    }
    return 1;
}

static FtrmFlatMap *CreateFlatMap(const char *packsDirectory, const char *mapPath, int world, bool withVehicle,
                                  char *error, int errorSize) {
    if (packsDirectory == nullptr || mapPath == nullptr) {
        Report(error, errorSize, "no Packs folder or map");
        return nullptr;
    }
    UseHostedThreadDefaults();
    fvr_flat_map_desc desc = FVR_INIT(fvr_flat_map_desc);
    desc.packs_directory = packsDirectory;
    desc.flags = (withVehicle ? FVR_FLAT_MAP_INCLUDE_VEHICLE : 0u) |
            (world == FTRM_WORLD_TMUNLIMITER ? FVR_FLAT_MAP_TMUNLIMITER : 0u) |
            (world == FTRM_WORLD_TMUNLIMITER_1302 ? FVR_FLAT_MAP_TMUNLIMITER_1302 : 0u) |
            (world == FTRM_WORLD_TMUNLIMITER_13 ? FVR_FLAT_MAP_TMUNLIMITER_13 : 0u) |
            (world == FTRM_WORLD_TMUNLIMITER_20 ? FVR_FLAT_MAP_TMUNLIMITER_20 : 0u) |
            (world == FTRM_WORLD_MAP_SIZE ? FVR_FLAT_MAP_MAP_SIZE : 0u);
    desc.path = mapPath;
    fvr_flat_map map = nullptr;
    if (fvr_flat_map_create(&desc, &map) != FVR_OK) {
        Report(error, errorSize, LastError("the map could not be loaded"));
        return nullptr;
    }
    return reinterpret_cast<FtrmFlatMap *>(map);
}

FTRM_EXPORT FtrmFlatMap *ftrm_flat_map_create(const char *packsDirectory, const char *mapPath, char *error,
                                              int errorSize) {
    return CreateFlatMap(packsDirectory, mapPath, FTRM_WORLD_GAME, false, error, errorSize);
}

FTRM_EXPORT FtrmFlatMap *ftrm_flat_map_create_with_vehicle(const char *packsDirectory, const char *mapPath,
                                                           char *error, int errorSize) {
    return CreateFlatMap(packsDirectory, mapPath, FTRM_WORLD_GAME, true, error, errorSize);
}

FTRM_EXPORT FtrmFlatMap *ftrm_flat_map_create_in_world(const char *packsDirectory, const char *mapPath, int world,
                                                       int withVehicle, char *error, int errorSize) {
    if (!KnownWorld(world)) {
        Report(error, errorSize, "this module cannot build the map that way");
        return nullptr;
    }
    return CreateFlatMap(packsDirectory, mapPath, world, withVehicle != 0, error, errorSize);
}

FTRM_EXPORT int ftrm_flat_map_mesh_count(const FtrmFlatMap *map) {
    return static_cast<int>(fvr_flat_map_mesh_count(
            reinterpret_cast<fvr_flat_map>(const_cast<FtrmFlatMap *>(map))));
}

FTRM_EXPORT int ftrm_flat_map_mesh(const FtrmFlatMap *map, int index, const FtrmFlatVertex **vertices,
                                   int *vertexCount, int *flags) {
    if (map == nullptr || index < 0 || vertices == nullptr || vertexCount == nullptr || flags == nullptr) return 0;
    fvr_flat_mesh mesh = FVR_INIT(fvr_flat_mesh);
    if (fvr_flat_map_get_mesh(reinterpret_cast<fvr_flat_map>(const_cast<FtrmFlatMap *>(map)),
                              static_cast<std::uint32_t>(index), &mesh) != FVR_OK) {
        return 0;
    }
    static_assert(sizeof(FtrmFlatVertex) == sizeof(fvr_flat_vertex), "the two vertex layouts are the same");
    *vertices = reinterpret_cast<const FtrmFlatVertex *>(mesh.vertices);
    *vertexCount = static_cast<int>(mesh.vertex_count);
    *flags = ((mesh.flags & FVR_FLAT_MESH_TRANSLUCENT) != 0u ? FTRM_FLAT_TRANSLUCENT : 0) |
            ((mesh.flags & FVR_FLAT_MESH_DOUBLE_SIDED) != 0u ? FTRM_FLAT_DOUBLE_SIDED : 0) |
            ((mesh.flags & FVR_FLAT_MESH_VEHICLE) != 0u ? FTRM_FLAT_VEHICLE : 0);
    return 1;
}

FTRM_EXPORT int ftrm_flat_map_mesh_motion(const FtrmFlatMap *map, int index) {
    if (map == nullptr || index < 0) return 0;
    fvr_flat_mesh mesh = FVR_INIT(fvr_flat_mesh);
    if (fvr_flat_map_get_mesh(reinterpret_cast<fvr_flat_map>(const_cast<FtrmFlatMap *>(map)),
                              static_cast<std::uint32_t>(index), &mesh) != FVR_OK) {
        return 0;
    }
    return static_cast<int>(mesh.motion);
}

FTRM_EXPORT int ftrm_flat_map_motion(const FtrmFlatMap *map, int motion, int raceTimeMs,
                                     const FtrmRecordedFrames *recorded, float transform[12]) {
    if (map == nullptr || motion <= 0 || transform == nullptr) return 0;
    fvr_recorded_frames frames = FVR_INIT(fvr_recorded_frames);
    if (recorded != nullptr && recorded->clockKnown != 0) {
        frames.clock_known = 1u;
        frames.clock_at_start_ms = recorded->clockAtStartMs;
    }
    return fvr_flat_map_motion(reinterpret_cast<fvr_flat_map>(const_cast<FtrmFlatMap *>(map)),
                               static_cast<std::uint32_t>(motion), raceTimeMs, &frames, transform) == FVR_OK ? 1 : 0;
}

FTRM_EXPORT void ftrm_flat_map_destroy(FtrmFlatMap *map) {
    fvr_flat_map_destroy(reinterpret_cast<fvr_flat_map>(map));
}

FTRM_EXPORT const char *ftrm_device_notice(FtrmModule *module) {
    if (module == nullptr || module->context == nullptr) return nullptr;
    fvr_vulkan_handles handles = FVR_INIT(fvr_vulkan_handles);
    module->notice.clear();
    if (fvr_context_get_vulkan(module->context, &handles) == FVR_OK && handles.software != 0u)
        module->notice = "No usable GPU was found: the CPU draws the In-game view, slowly.";
    // The map's custom sign images left out because they did not fit in memory.
    const std::string left = module->race != nullptr ? fvr_race_load_notice(module->race) : "";
    if (!left.empty()) module->notice += (module->notice.empty() ? "" : " ") + left;
    return module->notice.empty() ? nullptr : module->notice.c_str();
}

FTRM_EXPORT int ftrm_upload(FtrmModule *module, char *error, int errorSize) {
    if (module == nullptr) return 0;
    if (!module->uploaded) {
        Report(error, errorSize, "no map is prepared");
        return 0;
    }
    return 1;
}

// Optional API 4 feature. The normal renderer and its textures remain active.
FTRM_EXPORT void ftrm_set_track_wireframe(FtrmModule *module, int enabled) {
    if (module) module->trackWireframe.store(enabled != 0, std::memory_order_relaxed);
}

// Optional API 4 feature: the wire ftrm_set_track_wireframe shows.
FTRM_EXPORT int ftrm_set_track_wire(FtrmModule *module, const FtrmWirePart *parts, int count) {
    if (module == nullptr || module->race == nullptr || count < 0 || (count > 0 && parts == nullptr)) return 0;
    std::vector<FtrmModule::WirePart> wire;
    wire.reserve(static_cast<std::size_t>(count));
    for (int index = 0; index < count; ++index) {
        const FtrmWirePart &part = parts[index];
        if (part.pointCount < 0 || part.indexCount < 0 || (part.pointCount > 0 && part.points == nullptr) ||
            (part.indexCount > 0 && part.lines == nullptr))
            return 0;
        FtrmModule::WirePart kept;
        kept.motion = part.motion;
        kept.points.assign(part.points, part.points + static_cast<std::size_t>(part.pointCount) * 7u);
        kept.lines.assign(part.lines, part.lines + part.indexCount);
        wire.push_back(std::move(kept));
    }
    module->trackWire = std::move(wire);
    return ApplyTrackWire(module) ? 1 : 0;
}

FTRM_EXPORT void ftrm_set_controls(FtrmModule *module,
                                   const FtrmControl *controls, int count) {
    if (module == nullptr) return;
    module->pendingControls = ToControls(controls, count);
    module->controlsPending = true;
    module->controlCount = count;
}

FTRM_EXPORT int ftrm_share_frames(FtrmModule *module, int width, int height,
                                  int count, FtrmSharedFrames *frames,
                                  char *error, int errorSize) {
    if (module == nullptr || frames == nullptr || width <= 0 || height <= 0 ||
        count < 2 || count > FTRM_MAX_SHARED_FRAMES) {
        Report(error, errorSize, "the shared frames' settings are invalid");
        return 0;
    }
    if (module->context == nullptr) {
        Report(error, errorSize, "no map is loaded");
        return 0;
    }
    // Waits for frames still drawing into the old images.
    if (module->frames != nullptr) fvr_target_destroy(module->frames);
    module->frames = nullptr;
    fvr_shared_target_desc desc = FVR_INIT(fvr_shared_target_desc);
    desc.width = static_cast<std::uint32_t>(width);
    desc.height = static_cast<std::uint32_t>(height);
    desc.format = FVR_FORMAT_RGBA8;
    desc.slot_count = static_cast<std::uint32_t>(count);
    desc.handle_type = static_cast<std::uint32_t>(Kept().handleType);
    if (fvr_target_create_shared(module->context, &desc, &module->frames) != FVR_OK) {
        Report(error, errorSize, LastError("the shared frames could not be made"));
        module->frames = nullptr;
        return 0;
    }
    *frames = FtrmSharedFrames{};
    frames->count = count;
    frames->width = width;
    frames->height = height;
#if defined(_WIN32)
    frames->handleType = Kept().handleType != 0 ? Kept().handleType : FTRM_HANDLE_OPAQUE_WIN32;
#else
    frames->handleType = FTRM_HANDLE_OPAQUE_FD;
#endif
    for (int index = 0; index < count; ++index) {
        fvr_shared_slot_handles handles = FVR_INIT(fvr_shared_slot_handles);
        if (fvr_target_export_shared(module->frames, static_cast<std::uint32_t>(index),
                                     &handles) != FVR_OK) {
            Report(error, errorSize, LastError("the shared frames could not be exported"));
            fvr_target_destroy(module->frames);
            module->frames = nullptr;
            return 0;
        }
        frames->memorySize = handles.memory_size;
#if defined(_WIN32)
        const auto handle = [](void *value) {
            return static_cast<long long>(reinterpret_cast<std::intptr_t>(value));
        };
        frames->memory[index] = handle(handles.memory_win32);
        frames->ready[index] = handle(handles.ready_win32);
        frames->released[index] = handle(handles.released_win32);
#else
        frames->memory[index] = handles.memory_fd;
        frames->ready[index] = handles.ready_fd;
        frames->released[index] = handles.released_fd;
#endif
    }
    return 1;
}

namespace {

// The frame drawn into `target` (the shared frames or the pixels' target):
// 1, 0 on failure (*error), FTRM_DRAW_FRAMES_REPLACED after a lost device,
// -1 while the host still holds the next shared frame.
int DrawInto(FtrmModule *module, const FtrmFrame *frame, fvr_target target, char *error, int errorSize) {
    try {
        std::string message;
        if (module->controlsPending) {
            module->controlsPending = false;
            module->controls = module->pendingControls;
            if (!module->clock->SetControls(std::move(module->pendingControls),
                                            &message)) {
                Report(error, errorSize, message);
                return 0;
            }
            module->pendingControls.clear();
        }
        // The game draws the car a tick behind its race clock; the host's
        // time is the car's.
        const double raceMs = frame->raceTimeMs + TickMs;
        std::uint32_t tick = 0u;
        float blend = 1.0f;
        TickFor(raceMs, &tick, &blend);
        bool movedBack = false;
        if (!module->clock->SeekTo(tick, &message, &movedBack)) {
            Report(error, errorSize, message);
            return 0;
        }
        // A jump (a scrub, new controls) starts the car's effects afresh.
        const double delta = raceMs - module->previousRaceMs;
        const bool jumped = module->clock->TakeJumped() ||
                std::isnan(module->previousRaceMs) || delta < 0.0 || delta > 250.0;
        module->previousRaceMs = raceMs;

        const fvr_camera camera = ToCamera(frame->camera);
        fvr_race_view view = FVR_INIT(fvr_race_view);
        // (ForeverTAS draws its camera, runs and targets from its exact time)
        view.flags = FVR_RACE_VIEW_EXACT_CLOCK |
                (module->trackWireframe.load(std::memory_order_relaxed) ? FVR_RACE_VIEW_TRACK_WIREFRAME : 0u) | (frame->showCar != 0 ? 0u : FVR_RACE_VIEW_NO_CAR) |
                (movedBack || module->clock->TakeRestepped() ? FVR_RACE_VIEW_REWINDING : 0u) |
                (jumped ? FVR_RACE_VIEW_RESET : 0u);
        const bool gameCamera = frame->gameCamera >= 1 && frame->gameCamera <= 3;
        view.view_camera = gameCamera ? nullptr : &camera;
        view.camera = gameCamera ? static_cast<std::uint32_t>(frame->gameCamera) : 0u;
        // Countdown moments (negative race times) show the countdown.
        view.clock_ms = std::max(0.0, CountdownMs + raceMs);
        view.tick_blend = blend;
        const fvr_result drawn = fvr_race_render(module->race, target, &view, nullptr);
        if (drawn == FVR_ERROR_DEVICE) return Recover(module, error, errorSize);
        if (drawn == FVR_ERROR_NOT_READY) return -1;
        if (drawn != FVR_OK) {
            Report(error, errorSize, LastError("the frame failed to render"));
            return 0;
        }
        fvr_race_state state = FVR_INIT(fvr_race_state);
        fvr_race_get_state(module->race, &state);
        FtrmCarState &car = module->carState;
        car.raceTimeMs = frame->raceTimeMs;
        car.tick = tick;
        std::memcpy(car.position, state.position, sizeof car.position);
        car.shown = frame->showCar != 0 ? 1 : 0;
        car.controlCount = module->controlCount;
        ++car.framesDrawn;
        return 1;
    } catch (const std::exception &exception) {
        Report(error, errorSize, exception.what());
    } catch (...) {
        Report(error, errorSize, "the frame failed to render");
    }
    return 0;
}

}  // namespace

FTRM_EXPORT int ftrm_draw_shared(FtrmModule *module, const FtrmFrame *frame,
                                 int *slot, char *error, int errorSize) {
    if (module == nullptr || frame == nullptr || slot == nullptr) return 0;
    if (!module->uploaded || !module->clock) {
        Report(error, errorSize, "no map is loaded");
        return 0;
    }
    if (module->frames == nullptr) {
        Report(error, errorSize, "no shared frames to draw into");
        return 0;
    }
    const int drawn = DrawInto(module, frame, module->frames, error, errorSize);
    if (drawn == -1) {
        Report(error, errorSize, "the host still holds the next shared frame");
        return 0;
    }
    if (drawn != 1) return drawn;
    std::uint32_t last = 0u;
    if (fvr_target_last_slot(module->frames, &last) != FVR_OK) {
        Report(error, errorSize, LastError("the frame failed to render"));
        return 0;
    }
    *slot = static_cast<int>(last);
    return 1;
}

FTRM_EXPORT int ftrm_draw_pixels(FtrmModule *module, const FtrmFrame *frame, int width, int height,
                                 unsigned char *rgba, int rowBytes, char *error, int errorSize) {
    if (module == nullptr || frame == nullptr || rgba == nullptr || width <= 0 || height <= 0 ||
        rowBytes < 4 * width) {
        Report(error, errorSize, "the frame's settings are invalid");
        return 0;
    }
    if (!module->uploaded || !module->clock) {
        Report(error, errorSize, "no map is loaded");
        return 0;
    }
    if (module->pixels == nullptr || module->pixelsWidth != static_cast<std::uint32_t>(width) ||
        module->pixelsHeight != static_cast<std::uint32_t>(height)) {
        if (module->pixels != nullptr) fvr_target_destroy(module->pixels);
        module->pixels = nullptr;
        fvr_target_desc desc = FVR_INIT(fvr_target_desc);
        desc.width = static_cast<std::uint32_t>(width);
        desc.height = static_cast<std::uint32_t>(height);
        desc.format = FVR_FORMAT_RGBA8;
        if (fvr_target_create(module->context, &desc, &module->pixels) != FVR_OK) {
            Report(error, errorSize, LastError("the frame's target could not be made"));
            module->pixels = nullptr;
            return 0;
        }
        module->pixelsWidth = desc.width;
        module->pixelsHeight = desc.height;
    }
    const int drawn = DrawInto(module, frame, module->pixels, error, errorSize);
    if (drawn != 1) return drawn == -1 ? 0 : drawn;
    if (fvr_target_read_pixels(module->pixels, FVR_FORMAT_RGBA8, rgba,
                               static_cast<std::size_t>(rowBytes) * static_cast<std::size_t>(height),
                               static_cast<std::size_t>(rowBytes)) != FVR_OK) {
        Report(error, errorSize, LastError("the frame could not be read"));
        return 0;
    }
    // Opaque (the frame's alpha is whatever the passes left).
    for (int row = 0; row < height; ++row) {
        unsigned char *pixel = rgba + static_cast<std::size_t>(row) * static_cast<std::size_t>(rowBytes);
        for (int column = 0; column < width; ++column, pixel += 4) pixel[3] = 255u;
    }
    return 1;
}

FTRM_EXPORT void ftrm_frame_released(FtrmModule *module, int slot) {
    if (module == nullptr || module->frames == nullptr || slot < 0) return;
    fvr_target_release_slot(module->frames, static_cast<std::uint32_t>(slot));
}

namespace {

constexpr VkImageUsageFlags ImageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;

// The GPU for a host's window: a discrete one the library can run on
// first, else an integrated one, else any but a CPU (FOREVERTAS_VULKAN_GPU:
// its number, 1 for the first). Its index (fvr_context_desc::physical_device).
std::uint32_t PickGpu(VkInstance instance, std::uint32_t apiVersion, VkPhysicalDevice *picked) {
    std::uint32_t count = 0u;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    if (const char *forced = std::getenv("FOREVERTAS_VULKAN_GPU")) {
        const unsigned long number = std::strtoul(forced, nullptr, 10);
        if (number >= 1u && number <= count) {
            *picked = devices[number - 1u];
            return static_cast<std::uint32_t>(number);
        }
    }
    const auto rank = [](VkPhysicalDeviceType type) {
        switch (type) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 0;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 1;
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return 3;
        default: return 2;
        }
    };
    std::uint32_t best = 0u;
    int bestRank = 3;
    for (std::uint32_t index = 0u; index < count; ++index) {
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(devices[index], &properties);
        fvr_vulkan_requirements requirements = FVR_INIT(fvr_vulkan_requirements);
        requirements.api_version = apiVersion;
        if (rank(properties.deviceType) >= bestRank ||
            fvr_vulkan_requirements_get(devices[index], &requirements) != FVR_OK) {
            continue;
        }
        bestRank = rank(properties.deviceType);
        best = index + 1u;
        *picked = devices[index];
    }
    return best;
}

}  // namespace

FTRM_EXPORT int ftrm_vulkan_instance_extensions(const char *const **names, int *count,
                                                unsigned int *apiVersion) {
    if (names == nullptr || count == nullptr || apiVersion == nullptr) return 0;
    static fvr_vulkan_requirements requirements = FVR_INIT(fvr_vulkan_requirements);
    requirements.api_version = KeptApiVersion();
    if (fvr_vulkan_requirements_get(nullptr, &requirements) != FVR_OK) return 0;
    *names = requirements.instance_extensions;
    *count = static_cast<int>(requirements.instance_extension_count);
    *apiVersion = requirements.api_version;
    return 1;
}

FTRM_EXPORT int ftrm_vulkan_open(void *instance, unsigned int apiVersion,
                                 const char *const *deviceExtensions, int deviceExtensionCount,
                                 FtrmVulkanDevice *device, char *error, int errorSize) {
    if (instance == nullptr || device == nullptr || deviceExtensionCount < 0 ||
        (deviceExtensionCount > 0 && deviceExtensions == nullptr)) {
        Report(error, errorSize, "no Vulkan instance");
        return 0;
    }
    KeptDevice &kept = Kept();
    const auto fill = [&]() {
        *device = FtrmVulkanDevice{};
        device->physicalDevice = kept.physical;
        device->device = kept.device;
        device->queueFamily = kept.host.queue_family;
        device->queueIndex = kept.host.queue_index;
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(kept.physical, &properties);
        std::snprintf(device->name, sizeof device->name, "%s", properties.deviceName);
        return 1;
    };
    if (kept.device != VK_NULL_HANDLE) {
        if (kept.hostInstance && kept.instance == static_cast<VkInstance>(instance) && kept.shared) return fill();
        Report(error, errorSize, "the module already has a device of its own");
        return 0;
    }
    const VkInstance host = static_cast<VkInstance>(instance);
    const std::uint32_t version = apiVersion != 0u ? apiVersion : VK_API_VERSION_1_2;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    const std::uint32_t index = PickGpu(host, version, &physical);
    if (index == 0u) {
        Report(error, errorSize, "no graphics card here can draw In-game (it needs Vulkan 1.2)");
        return 0;
    }
    const std::vector<const char *> extensions(deviceExtensions, deviceExtensions + deviceExtensionCount);
    const VkDevice made = MakeKeptDevice(host, physical, index, extensions, version);
    if (made == VK_NULL_HANDLE || !kept.shared) {
        Report(error, errorSize, "the graphics card's device could not be made");
        return 0;
    }
    kept.instance = host;
    kept.hostInstance = true;
    kept.device = made;
    kept.physicalDevice = index;
    kept.hostExtensions.assign(deviceExtensions, deviceExtensions + deviceExtensionCount);
    kept.apiVersion = version;
    return fill();
}

FTRM_EXPORT int ftrm_vulkan_reopen(FtrmVulkanDevice *device, char *error, int errorSize) {
    KeptDevice &kept = Kept();
    if (device == nullptr || !kept.hostInstance || !kept.shared || kept.device == VK_NULL_HANDLE) {
        Report(error, errorSize, "no device of the host's to make again");
        return 0;
    }
    std::lock_guard<std::recursive_mutex> lock(kept.queueLock);
    std::vector<const char *> extensions;
    for (const std::string &name : kept.hostExtensions) extensions.push_back(name.c_str());
    const fvr_host_vulkan before = kept.host;
    const VkDevice made = MakeKeptDevice(kept.instance, kept.physical, kept.physicalDevice, extensions,
                                         kept.apiVersion);
    if (made == VK_NULL_HANDLE || !kept.shared) {
        kept.host = before;
        kept.shared = true;
        Report(error, errorSize, "the graphics card's device could not be made again");
        return 0;
    }
    kept.lost.push_back(kept.device);
    kept.device = made;
    std::fprintf(stderr, "forevertas-render-module: the device was lost; a new one is made\n");
    *device = FtrmVulkanDevice{};
    device->physicalDevice = kept.physical;
    device->device = kept.device;
    device->queueFamily = kept.host.queue_family;
    device->queueIndex = kept.host.queue_index;
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(kept.physical, &properties);
    std::snprintf(device->name, sizeof device->name, "%s", properties.deviceName);
    return 1;
}

FTRM_EXPORT void ftrm_allow_float64(int allowed) { Float64Allowed().store(allowed != 0); }

FTRM_EXPORT void ftrm_vulkan_lock_queue(void) { Kept().queueLock.lock(); }
FTRM_EXPORT void ftrm_vulkan_unlock_queue(void) { Kept().queueLock.unlock(); }

FTRM_EXPORT FtrmImage *ftrm_image_create(int width, int height, unsigned long long *image, char *error,
                                         int errorSize) {
    if (image == nullptr || width <= 0 || height <= 0) {
        Report(error, errorSize, "the frame image's settings are invalid");
        return nullptr;
    }
    *image = 0u;
    KeptDevice &kept = Kept();
    if (!kept.shared || !kept.hostInstance) {
        Report(error, errorSize, "no device shared with the window");
        return nullptr;
    }
    auto made = std::make_unique<FtrmImage>();
    {
        std::lock_guard<std::recursive_mutex> lock(kept.queueLock);
        made->device = kept.device;
    }
    const VkDevice device = made->device;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent = {static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), 1u};
    info.mipLevels = 1u;
    info.arrayLayers = 1u;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = ImageUsage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device, &info, nullptr, &made->image) != VK_SUCCESS) {
        Report(error, errorSize, "the frame image could not be made");
        return nullptr;
    }
    VkMemoryRequirements needs{};
    vkGetImageMemoryRequirements(device, made->image, &needs);
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(kept.physical, &memory);
    std::uint32_t type = memory.memoryTypeCount;
    for (std::uint32_t candidate = 0u; candidate < memory.memoryTypeCount && type == memory.memoryTypeCount;
         ++candidate) {
        if ((needs.memoryTypeBits & (1u << candidate)) != 0u &&
            (memory.memoryTypes[candidate].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0u) {
            type = candidate;
        }
    }
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = needs.size;
    allocate.memoryTypeIndex = type;
    if (type == memory.memoryTypeCount ||
        vkAllocateMemory(device, &allocate, nullptr, &made->memory) != VK_SUCCESS ||
        vkBindImageMemory(device, made->image, made->memory, 0u) != VK_SUCCESS) {
        if (made->memory != VK_NULL_HANDLE) vkFreeMemory(device, made->memory, nullptr);
        vkDestroyImage(device, made->image, nullptr);
        Report(error, errorSize, "no graphics memory for the frame image");
        return nullptr;
    }
    made->width = info.extent.width;
    made->height = info.extent.height;
    *image = reinterpret_cast<std::uintptr_t>(made->image);
    return made.release();
}

FTRM_EXPORT void ftrm_image_destroy(FtrmImage *image) {
    if (image == nullptr) return;
    KeptDevice &kept = Kept();
    std::lock_guard<std::recursive_mutex> lock(kept.queueLock);
    if (image->module != nullptr) {
        std::vector<FtrmImage *> &list = image->module->wrapped;
        list.erase(std::remove(list.begin(), list.end(), image), list.end());
    }
    if (image->target != nullptr) fvr_target_destroy(image->target);
    // (on the device it was made on: a lost one returns at once)
    vkDeviceWaitIdle(image->device);
    vkDestroyImage(image->device, image->image, nullptr);
    vkFreeMemory(image->device, image->memory, nullptr);
    delete image;
}

FTRM_EXPORT int ftrm_draw_image(FtrmModule *module, FtrmImage *image, const FtrmFrame *frame, char *error,
                                int errorSize) {
    if (module == nullptr || image == nullptr || frame == nullptr) return 0;
    if (!module->uploaded || !module->clock || module->context == nullptr) {
        Report(error, errorSize, "no map is loaded");
        return 0;
    }
    // (no queue lock here: the device takes it for each use of the queue,
    // not while pipelines compile)
    if (image->module != module || image->target == nullptr) {
        // (another module drew into it last: its target goes)
        if (image->module != nullptr) {
            std::vector<FtrmImage *> &list = image->module->wrapped;
            list.erase(std::remove(list.begin(), list.end(), image), list.end());
        }
        if (image->target != nullptr) fvr_target_destroy(image->target);
        image->target = nullptr;
        image->module = nullptr;
        // Each frame redraws all of it: whatever it held is discarded.
        fvr_vulkan_image_desc desc = FVR_INIT(fvr_vulkan_image_desc);
        desc.image = reinterpret_cast<std::uintptr_t>(image->image);
        desc.format = VK_FORMAT_R8G8B8A8_UNORM;
        desc.width = image->width;
        desc.height = image->height;
        desc.usage = ImageUsage;
        desc.layout_before = VK_IMAGE_LAYOUT_UNDEFINED;
        desc.layout_after = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        if (fvr_target_wrap_vulkan(module->context, &desc, &image->target) != FVR_OK) {
            image->target = nullptr;
            Report(error, errorSize, LastError("the frame image could not be drawn into"));
            return 0;
        }
        image->module = module;
        module->wrapped.push_back(image);
    }
    const int drawn = DrawInto(module, frame, image->target, error, errorSize);
    if (drawn == -1) {
        Report(error, errorSize, "the frame failed to render");
        return 0;
    }
    return drawn;
}

FTRM_EXPORT int ftrm_car_state(FtrmModule *module, FtrmCarState *state) {
    if (module == nullptr || state == nullptr || module->carState.framesDrawn == 0u) return 0;
    *state = module->carState;
    return 1;
}

FTRM_EXPORT void ftrm_release(FtrmModule *module) {
    if (module == nullptr) return;
    module->Release();
}

FTRM_EXPORT int ftrm_set_vehicle_skin(FtrmModule *module, const char *skin, char *error, int errorSize) {
    if (module == nullptr) return 0;
    const std::string wanted = skin != nullptr ? skin : "";
    if (module->race != nullptr && fvr_race_set_vehicle_skin(module->race, wanted.c_str()) != FVR_OK) {
        Report(error, errorSize, LastError("the car's skin could not be loaded"));
        return 0;
    }
    module->vehicleSkin = wanted;
    return 1;
}

FTRM_EXPORT int ftrm_profile_vehicle_skin(FtrmModule *module, int vehicle, char *buffer, int bufferSize) {
    if (module == nullptr || module->context == nullptr || vehicle < 0 || bufferSize < 0) return -1;
    std::size_t length = 0u;
    if (fvr_context_profile_vehicle_skin(module->context, static_cast<std::uint32_t>(vehicle), buffer,
                                         static_cast<std::size_t>(bufferSize), &length) != FVR_OK)
        return -1;
    return static_cast<int>(length);
}

FTRM_EXPORT int ftrm_vehicle_skins(FtrmModule *module, int vehicle, void (*each)(void *user, const char *skin),
                                   void *user) {
    if (module == nullptr || module->context == nullptr || vehicle < 0) return -1;
    std::uint32_t count = 0u;
    if (fvr_context_vehicle_skins(module->context, static_cast<std::uint32_t>(vehicle), each, user, &count) != FVR_OK)
        return -1;
    return static_cast<int>(count);
}

FTRM_EXPORT void ftrm_destroy(FtrmModule *module) {
    if (module == nullptr) return;
    module->Release();
    delete module;
}

namespace {

// One export; allowGpu: AV1 on the GPU's encoder when it has one.
// *gpuFailed: the GPU's encoder failed (the export can go again on the CPU).
int ExportVideo(const FtrmVideoSettings *settings, int world, const RecordedFrames &frames, FtrmVideoProgress progress, void *user,
                const volatile int *cancel, char *error, int errorSize, bool allowGpu, bool *gpuFailed) {
    if (settings == nullptr || settings->mapPath == nullptr ||
        settings->outputPath == nullptr || settings->width <= 0 ||
        settings->height <= 0 || settings->framesPerSecond <= 0 ||
        settings->packsDirectory == nullptr) {
        Report(error, errorSize, "the video settings are incomplete");
        return 0;
    }
    UseHostedThreadDefaults();
    fvr_context context = nullptr;
    fvr_race race = nullptr;
    fvr_target target = nullptr;
    fvr_video_encoder gpuEncoder = nullptr;
    const auto fail = [&](const std::string &message) {
        Report(error, errorSize, message);
        if (gpuEncoder != nullptr) fvr_video_encoder_destroy(gpuEncoder);
        if (target != nullptr) fvr_target_destroy(target);
        if (race != nullptr) fvr_race_destroy(race);
        if (context != nullptr) fvr_context_destroy(context);
        return 0;
    };
    try {
        std::string message;
        const bool av1 = settings->codec != FTRM_VIDEO_H264;
        // AV1 on the GPU's own encoder when it has one (FOREVERTAS_VIDEO_CPU:
        // on the CPU anyway)
        const bool gpuWanted = allowGpu && av1 && std::getenv("FOREVERTAS_VIDEO_CPU") == nullptr;
        context = CreateContext(settings->packsDirectory,
                                settings->cacheDirectory ? settings->cacheDirectory : "",
                                Kept().physicalDevice, &message, gpuWanted);
        if (context == nullptr) return fail(message);
        std::vector<std::uint8_t> challenge;
        if (!ReadChallenge(context, settings->mapPath, &challenge, &message)) return fail(message);
        race = CreateRace(context, challenge, world, frames, &message);
        if (race == nullptr) return fail(message);
        const std::vector<fvr_control_event> controls =
                ToControls(settings->controls, settings->controlCount);
        if (fvr_race_set_controls(race, controls.data(),
                                  static_cast<std::uint32_t>(controls.size())) != FVR_OK) {
            return fail(LastError("the run's controls were refused"));
        }
        // Even sizes, as 4:2:0 video needs.
        const int width = settings->width & ~1;
        const int height = settings->height & ~1;
        fvr_target_desc targetDesc = FVR_INIT(fvr_target_desc);
        targetDesc.width = static_cast<std::uint32_t>(width);
        targetDesc.height = static_cast<std::uint32_t>(height);
        targetDesc.format = FVR_FORMAT_RGBA8;
        if (fvr_target_create(context, &targetDesc, &target) != FVR_OK) {
            return fail(LastError("the video frame could not be allocated"));
        }
        std::string encoderNote;
        if (gpuWanted) {
            fvr_video_encoder_desc encoderDesc = FVR_INIT(fvr_video_encoder_desc);
            encoderDesc.codec = FVR_VIDEO_AV1;
            encoderDesc.width = static_cast<std::uint32_t>(width);
            encoderDesc.height = static_cast<std::uint32_t>(height);
            encoderDesc.frames_per_second = static_cast<std::uint32_t>(settings->framesPerSecond);
            if (const char *quality = std::getenv("FOREVERTAS_VIDEO_QUALITY")) {
                encoderDesc.quality = static_cast<std::uint32_t>(std::atoi(quality));
            }
            if (fvr_video_encoder_create(context, &encoderDesc, &gpuEncoder) != FVR_OK) {
                gpuEncoder = nullptr;
                encoderNote = "AV1 on the CPU (" + LastError("the GPU has no AV1 encoder") + ")";
            } else {
                encoderNote = "AV1 on the GPU";
            }
        } else {
            encoderNote = av1 ? "AV1 on the CPU" : "H.264 on the CPU";
        }
        forevertas_module::VideoWriter writer;
        if (gpuEncoder != nullptr) {
            const std::uint8_t *header = nullptr;
            std::size_t headerSize = 0u;
            if (fvr_video_encoder_sequence_header(gpuEncoder, &header, &headerSize) != FVR_OK ||
                !writer.OpenEncoded(settings->outputPath, width, height, settings->framesPerSecond, header,
                                    headerSize, &message)) {
                *gpuFailed = true;
                return fail(message.empty() ? LastError("the GPU encoder gave no sequence header") : message);
            }
        } else if (!writer.Open(settings->outputPath, width, height, settings->framesPerSecond,
                                av1 ? forevertas_module::VideoCodec::Av1 : forevertas_module::VideoCodec::H264,
                                settings->bitrateKbps, &message)) {
            return fail(message);
        }
        // the GPU's encoded frames, written as they come
        const auto writeEncoded = [&]() {
            fvr_video_packet packet = FVR_INIT(fvr_video_packet);
            fvr_result result = FVR_OK;
            while ((result = fvr_video_encoder_next(gpuEncoder, &packet)) == FVR_OK) {
                if (!writer.WriteEncoded(packet.bytes, packet.byte_count, packet.key != 0u, &message)) return false;
            }
            if (result != FVR_ERROR_NOT_READY) message = LastError("the GPU failed to encode a frame");
            return result == FVR_ERROR_NOT_READY;
        };
        // From the countdown to the run's end, then a second more.
        const double totalMs = CountdownMs + std::max(0, settings->durationMs) + 1000.0;
        const int frameCount = static_cast<int>(
                std::ceil(totalMs * settings->framesPerSecond / 1000.0));
        std::vector<unsigned char> rgba(gpuEncoder != nullptr ? 0u : static_cast<std::size_t>(width) * height * 4);
        std::uint32_t raceTick = 0u;
        for (int index = 0; index < frameCount; ++index) {
            if (cancel != nullptr && *cancel != 0) {
                writer.Close(&message);
                std::error_code ignored;
                std::filesystem::remove(std::filesystem::u8path(settings->outputPath), ignored);
                return fail("the export was stopped");
            }
            const double clockMs = index * 1000.0 / settings->framesPerSecond;
            fvr_race_view view = FVR_INIT(fvr_race_view);
            view.flags = FVR_RACE_VIEW_HUD | FVR_RACE_VIEW_INTERFACE_TIME;
            view.camera = static_cast<std::uint32_t>(std::clamp(settings->camera, 1, 3));
            view.clock_ms = clockMs;
            view.interface_time_ms = static_cast<std::int64_t>(clockMs);
            const double raceMs = clockMs - CountdownMs;
            if (raceMs > 0.0) {
                std::uint32_t tick = 0u;
                float blend = 1.0f;
                TickFor(raceMs, &tick, &blend);
                if (tick > raceTick) {
                    if (fvr_race_step(race, tick - raceTick) != FVR_OK) {
                        return fail(LastError("the race could not be stepped"));
                    }
                    raceTick = tick;
                }
                view.tick_blend = blend;
            }
            if (fvr_race_render(race, target, &view, nullptr) != FVR_OK) {
                return fail(LastError("the frame failed to render"));
            }
            if (gpuEncoder != nullptr) {
                if (fvr_video_encoder_encode(gpuEncoder, target) != FVR_OK) {
                    *gpuFailed = true;
                    return fail(LastError("the GPU failed to encode a frame"));
                }
                if (!writeEncoded()) {
                    *gpuFailed = true;
                    return fail(message);
                }
            } else {
                if (fvr_target_read_pixels(target, FVR_FORMAT_RGBA8, rgba.data(), rgba.size(), 0u) != FVR_OK) {
                    return fail(LastError("the frame failed to render"));
                }
                if (!writer.Write(rgba.data(), &message)) return fail(message);
            }
            if (progress != nullptr) progress(user, index + 1, frameCount);
        }
        if (gpuEncoder != nullptr) {
            if (fvr_video_encoder_finish(gpuEncoder) != FVR_OK) {
                *gpuFailed = true;
                return fail(LastError("the GPU failed to encode a frame"));
            }
            if (!writeEncoded()) {
                *gpuFailed = true;
                return fail(message);
            }
            fvr_video_encoder_destroy(gpuEncoder);
            gpuEncoder = nullptr;
        }
        if (!writer.Close(&message)) return fail(message);
        // (said beside the success: which encoder made the file)
        Report(error, errorSize, encoderNote);
        fvr_target_destroy(target);
        fvr_race_destroy(race);
        fvr_context_destroy(context);
        return 1;
    } catch (const std::exception &exception) {
        return fail(exception.what());
    } catch (...) {
        return fail("the video failed to render");
    }
}

}  // namespace

FTRM_EXPORT int ftrm_export_video_with_frames(const FtrmVideoSettings *settings, int world,
                                              const FtrmRecordedFrames *recorded,
                                              FtrmVideoProgress progress, void *user,
                                              const volatile int *cancel, char *error,
                                              int errorSize) {
    const RecordedFrames frames(recorded);
    if (!KnownWorld(world)) {
        Report(error, errorSize, "this module cannot build the map that way");
        return 0;
    }
    bool gpuFailed = false;
    if (ExportVideo(settings, world, frames, progress, user, cancel, error, errorSize, true, &gpuFailed) != 0) return 1;
    if (!gpuFailed || (cancel != nullptr && *cancel != 0)) return 0;
    // The GPU's encoder failed (a driver's): all of it again on the CPU.
    const std::string why = error != nullptr ? std::string(error) : std::string();
    if (ExportVideo(settings, world, frames, progress, user, cancel, error, errorSize, false, &gpuFailed) == 0) return 0;
    Report(error, errorSize, "AV1 on the CPU (the GPU's encoder failed: " + why + ")");
    return 1;
}

FTRM_EXPORT int ftrm_export_video_in_world(const FtrmVideoSettings *settings, int world,
                                           FtrmVideoProgress progress, void *user,
                                           const volatile int *cancel, char *error,
                                           int errorSize) {
    return ftrm_export_video_with_frames(settings, world, nullptr, progress, user, cancel, error, errorSize);
}

FTRM_EXPORT int ftrm_export_video(const FtrmVideoSettings *settings,
                                  FtrmVideoProgress progress, void *user,
                                  const volatile int *cancel, char *error,
                                  int errorSize) {
    return ftrm_export_video_in_world(settings, FTRM_WORLD_GAME, progress, user, cancel, error, errorSize);
}
