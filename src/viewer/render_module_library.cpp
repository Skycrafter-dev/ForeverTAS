#include "viewer/render_module_library.h"
#include "diagnostics/diagnostics_log.h"
#include "viewer/qt_vulkan_lock.h"

#include <QWindow>
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QThread>
#include <QLibrary>
#include <QQuickGraphicsDevice>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QStringList>
#include <QVersionNumber>
#include <QVulkanFunctions>
#include <QVulkanInstance>
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0) && __has_include(<rhi/qrhi.h>)
#include <rhi/qrhi.h>
#define FOREVERTAS_REPLACES_LOST_DEVICE 1
#endif

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <cstdio>
#include <algorithm>
#include <array>
#include <atomic>
#include <memory>
#include <set>
#include <vector>

namespace forevertas::viewer {

using forevervalidator::experimental::PhysicsSandboxInputAction;
using forevervalidator::experimental::PhysicsSandboxInputEvent;
using forevervalidator::experimental::PhysicsSandboxInputValueKind;
using forevervalidator::experimental::PhysicsSandboxSwitchState;

const RenderModuleLibrary &LoadedRenderModule() {
    static const RenderModuleLibrary library = [] {
        RenderModuleLibrary result;
        QStringList candidates;
        const QString overridePath =
                qEnvironmentVariable("FOREVERTAS_RENDER_MODULE");
        if (!overridePath.isEmpty()) {
            candidates << overridePath;
        }
        const QString base = QCoreApplication::applicationDirPath();
        candidates << base + QStringLiteral("/forevertas-render-module")
                   << base + QStringLiteral("/../lib/forevertas-render-module");
        for (const QString &candidate : candidates) {
#ifdef Q_OS_WIN
            if (candidate == overridePath) {
                // Windows looks for a DLL's own DLLs beside the executable: a
                // module elsewhere takes them from its own folder instead (the
                // load below then finds it already loaded)
                const QString file = QDir::toNativeSeparators(QFileInfo(candidate).absoluteFilePath());
                LoadLibraryExW(reinterpret_cast<const wchar_t *>(file.utf16()), nullptr,
                               LOAD_WITH_ALTERED_SEARCH_PATH);
            }
#endif
            // Kept loaded for the rest of the run.
            auto *const module = new QLibrary(candidate);
            if (!module->load()) {
                diagnostics::Log("render module %s: not loaded: %s", qUtf8Printable(candidate),
                                 qUtf8Printable(module->errorString()));
                if (candidate == overridePath) {
                    qWarning().noquote() << "render module not loaded:"
                                         << module->errorString();
                }
                delete module;
                if (candidate == overridePath) {
                    break;  // only the module asked for, never another
                }
                continue;
            }
            const auto resolve = [module](const char *name) {
                return module->resolve(name);
            };
            const auto version = reinterpret_cast<FtrmApiVersionFunction>(resolve("ftrm_api_version"));
            const auto label = reinterpret_cast<FtrmModeLabelFunction>(resolve("ftrm_mode_label"));
            result.create = reinterpret_cast<FtrmCreateFunction>(resolve("ftrm_create"));
            result.prepare = reinterpret_cast<FtrmPrepareFunction>(resolve("ftrm_prepare"));
            result.setMapWorld = reinterpret_cast<FtrmSetMapWorldFunction>(resolve("ftrm_set_map_world"));
            result.setRecordedFrames = reinterpret_cast<FtrmSetRecordedFramesFunction>(
                    resolve("ftrm_set_recorded_frames"));
            result.upload = reinterpret_cast<FtrmUploadFunction>(resolve("ftrm_upload"));
            result.setControls = reinterpret_cast<FtrmSetControlsFunction>(resolve("ftrm_set_controls"));
            result.setTrackWireframe = reinterpret_cast<FtrmSetTrackWireframeFunction>(
                    resolve("ftrm_set_track_wireframe"));
            result.setTrackWire = reinterpret_cast<FtrmSetTrackWireFunction>(resolve("ftrm_set_track_wire"));
            result.release = reinterpret_cast<FtrmReleaseFunction>(resolve("ftrm_release"));
            result.destroy = reinterpret_cast<FtrmDestroyFunction>(resolve("ftrm_destroy"));
            result.allowFloat64 = reinterpret_cast<FtrmAllowFloat64Function>(resolve("ftrm_allow_float64"));
            result.exportVideo = reinterpret_cast<FtrmExportVideoFunction>(resolve("ftrm_export_video"));
            result.exportVideoInWorld = reinterpret_cast<FtrmExportVideoInWorldFunction>(
                    resolve("ftrm_export_video_in_world"));
            result.exportVideoWithFrames = reinterpret_cast<FtrmExportVideoWithFramesFunction>(
                    resolve("ftrm_export_video_with_frames"));
            result.carState = reinterpret_cast<FtrmCarStateFunction>(resolve("ftrm_car_state"));
            result.deviceNotice = reinterpret_cast<FtrmDeviceNoticeFunction>(resolve("ftrm_device_notice"));
            result.drawPixels = reinterpret_cast<FtrmDrawPixelsFunction>(resolve("ftrm_draw_pixels"));
            result.flatMapCreate = reinterpret_cast<FtrmFlatMapCreateFunction>(resolve("ftrm_flat_map_create"));
            result.flatMapCreateWithVehicle = reinterpret_cast<FtrmFlatMapCreateWithVehicleFunction>(
                    resolve("ftrm_flat_map_create_with_vehicle"));
            result.flatMapCreateInWorld = reinterpret_cast<FtrmFlatMapCreateInWorldFunction>(
                    resolve("ftrm_flat_map_create_in_world"));
            result.flatMapMeshCount =
                    reinterpret_cast<FtrmFlatMapMeshCountFunction>(resolve("ftrm_flat_map_mesh_count"));
            result.flatMapMesh = reinterpret_cast<FtrmFlatMapMeshFunction>(resolve("ftrm_flat_map_mesh"));
            result.flatMapMeshMotion = reinterpret_cast<FtrmFlatMapMeshMotionFunction>(
                    resolve("ftrm_flat_map_mesh_motion"));
            result.flatMapMotion = reinterpret_cast<FtrmFlatMapMotionFunction>(resolve("ftrm_flat_map_motion"));
            result.flatMapDestroy = reinterpret_cast<FtrmFlatMapDestroyFunction>(resolve("ftrm_flat_map_destroy"));
            result.vulkanInstanceExtensions = reinterpret_cast<FtrmVulkanInstanceExtensionsFunction>(
                    resolve("ftrm_vulkan_instance_extensions"));
            result.vulkanOpen = reinterpret_cast<FtrmVulkanOpenFunction>(resolve("ftrm_vulkan_open"));
            result.vulkanReopen = reinterpret_cast<FtrmVulkanReopenFunction>(resolve("ftrm_vulkan_reopen"));
            result.lockQueue = reinterpret_cast<FtrmVulkanLockQueueFunction>(resolve("ftrm_vulkan_lock_queue"));
            result.unlockQueue =
                    reinterpret_cast<FtrmVulkanUnlockQueueFunction>(resolve("ftrm_vulkan_unlock_queue"));
            result.imageCreate = reinterpret_cast<FtrmImageCreateFunction>(resolve("ftrm_image_create"));
            result.imageDestroy = reinterpret_cast<FtrmImageDestroyFunction>(resolve("ftrm_image_destroy"));
            result.drawImage = reinterpret_cast<FtrmDrawImageFunction>(resolve("ftrm_draw_image"));
            result.version = version != nullptr ? version() : -1;
            const bool draws = result.version == FTRM_API_VERSION && result.vulkanInstanceExtensions != nullptr &&
                    result.vulkanOpen != nullptr && result.lockQueue != nullptr && result.unlockQueue != nullptr &&
                    result.imageCreate != nullptr && result.imageDestroy != nullptr && result.drawImage != nullptr;
            if (label == nullptr || !draws || result.create == nullptr || result.prepare == nullptr ||
                result.upload == nullptr || result.setControls == nullptr || result.release == nullptr ||
                result.destroy == nullptr) {
                diagnostics::Log("render module %s: wrong version (%d, this app needs %d)", qUtf8Printable(candidate),
                                 result.version, FTRM_API_VERSION);
                if (candidate == overridePath) {
                    qWarning() << "render module not loaded: wrong version";
                }
                module->unload();
                delete module;
                result = {};
                if (candidate == overridePath) {
                    break;
                }
                continue;
            }
            result.label = QString::fromUtf8(label());
            result.fileName = module->fileName();
            result.path = module->fileName();
            result.loaded = true;
            diagnostics::Log("render module %s: loaded (%s, version %d)%s",
                             qUtf8Printable(module->fileName()), qUtf8Printable(result.label),
                             result.version,
                             result.exportVideo != nullptr ? ", video export" : "");
            break;
        }
        return result;
    }();
    return library;
}

QString TMUnlimiterMapUnsupported() {
    return QObject::tr("The In-game module is older than this app and can't build this map as TMUnlimiter does.");
}

bool PrepareModuleMap(const RenderModuleLibrary &library, FtrmModule *module, const char *map, int mapWorld,
                      const RecordedFrames &frames, char *error, int errorSize) {
    if ((mapWorld != FTRM_WORLD_GAME &&
         (library.setMapWorld == nullptr || library.setMapWorld(module, mapWorld) == 0)) ||
        (!frames.empty() && library.setRecordedFrames == nullptr)) {
        if (error != nullptr && errorSize > 0)
            std::snprintf(error, static_cast<std::size_t>(errorSize), "%s",
                          TMUnlimiterMapUnsupported().toUtf8().constData());
        return false;
    }
    if (!frames.empty()) {
        const FtrmRecordedFrames recorded = frames.forModule();
        library.setRecordedFrames(module, &recorded);
    }
    return library.prepare(module, map, 0, error, errorSize) != 0;
}

namespace {

struct ModuleVulkan {
    // Never freed: the module's device, made on it, lasts the run (the
    // process ends with both; freeing it after the application object is
    // gone would crash).
    QVulkanInstance *instance = nullptr;
    FtrmVulkanDevice device{};
    // The preview worker rechecks this before using a queued request.
    std::atomic<bool> ready{false};
    QString problem;
    QString driver;
    std::uint64_t memory = 0u;
    std::set<const QQuickWindow *> windows;
};

ModuleVulkan &Vulkan() {
    static ModuleVulkan vulkan;
    return vulkan;
}

QString Tr(const char *text) {
    return QCoreApplication::translate("RenderModuleView", text);
}

// The module's queue, held by a window while it submits and presents its
// frame (from its scene recorded to the frame's end; the render thread's, or
// the GUI thread's with the basic render loop). Not while the module draws in
// it: the module's own threads submit parts of that frame and wait for the
// queue, which a frame held all along kept from them. (A frame that fails to
// end normally may end without afterFrameEnd: the lock is then taken only
// once.)
thread_local bool tFrameHoldsQueue = false;

void HoldQueueForFrame() {
    if (tFrameHoldsQueue) return;
    LoadedRenderModule().lockQueue();
    tFrameHoldsQueue = true;
}

void ReleaseQueueAfterFrame() {
    if (!tFrameHoldsQueue) return;
    tFrameHoldsQueue = false;
    LoadedRenderModule().unlockQueue();
}

std::atomic<int> &Generation() {
    static std::atomic<int> generation{0};
    return generation;
}

// Qt's submissions and waits outside a window's frame hold the queue too.
void LockQueueInQt(QVulkanInstance *instance, const FtrmVulkanDevice &device) {
    const RenderModuleLibrary &library = LoadedRenderModule();
    if (!LockQueueInQtCalls(instance, static_cast<VkDevice>(device.device), library.lockQueue, library.unlockQueue)) {
        diagnostics::Log("in-game: Qt's waits for the graphics card do not hold the shared queue");
    }
}

// Tries over a few seconds: the card can take a moment to come back.
constexpr int kReopenAttempts = 20;
constexpr int kReopenWaitMs = 250;

// The render thread, the window's scene graph invalidated: when that was the
// device lost, the window gets a new one before it makes its renderer again.
// (Qt before 6.6: never replaced.)
void ReplaceLostDevice(QQuickWindow *window) {
#if defined(FOREVERTAS_REPLACES_LOST_DEVICE)
    QRhi *const rhi = window->rhi();
    if (rhi == nullptr || !rhi->isDeviceLost()) return;   // (hidden or closed, not lost)
    const RenderModuleLibrary &library = LoadedRenderModule();
    diagnostics::Log("in-game: the graphics card was lost (it stopped, and was reset)");
    FtrmVulkanDevice device{};
    std::array<char, 1024> error{};
    bool made = false;
    for (int attempt = 0; attempt < kReopenAttempts && library.vulkanReopen != nullptr && !made; ++attempt) {
        if (attempt > 0) QThread::msleep(kReopenWaitMs);
        made = library.vulkanReopen(&device, error.data(), static_cast<int>(error.size())) != 0;
    }
    if (made) {
        LockQueueInQt(window->vulkanInstance(), device);
        window->setGraphicsDevice(QQuickGraphicsDevice::fromDeviceObjects(
                static_cast<VkPhysicalDevice>(device.physicalDevice), static_cast<VkDevice>(device.device),
                static_cast<int>(device.queueFamily), static_cast<int>(device.queueIndex)));
        diagnostics::Log("in-game: the window and In-game draw on a new device");
    } else {
        // (Qt's own device then)
        window->setGraphicsDevice(QQuickGraphicsDevice());
        diagnostics::Log("in-game: no new device (%s): the window draws on its own, In-game is off",
                         library.vulkanReopen != nullptr ? error.data() : "the module cannot make one");
    }
    QMetaObject::invokeMethod(qApp, [window = QPointer<QQuickWindow>(window), made, device] {
        ModuleVulkan &vulkan = Vulkan();
        if (made) {
            vulkan.device = device;
        } else {
            vulkan.ready = false;
            vulkan.problem = Tr("The graphics card stopped, and In-game could not start on it again. Restart "
                                "ForeverTAS to use In-game.");
            if (window) vulkan.windows.erase(window.data());
        }
        ++Generation();
        emit RenderModuleDeviceEvents::Instance().replaced();
    }, Qt::QueuedConnection);
#else
    static_cast<void>(window);
#endif
}

}  // namespace

bool StartRenderModuleVulkan() {
    const RenderModuleLibrary &library = LoadedRenderModule();
    ModuleVulkan &vulkan = Vulkan();
    if (!library.loaded) return false;
    const char *const *names = nullptr;
    int count = 0;
    unsigned int apiVersion = 0u;
    if (!library.vulkanInstanceExtensions(&names, &count, &apiVersion)) {
        vulkan.problem = Tr("In-game needs Vulkan 1.2, which this computer's graphics driver does not offer.");
        diagnostics::Log("in-game: no Vulkan for the module");
        return false;
    }
    auto *const instance = new QVulkanInstance;
    instance->setApiVersion(QVersionNumber(static_cast<int>(VK_API_VERSION_MAJOR(apiVersion)),
                                           static_cast<int>(VK_API_VERSION_MINOR(apiVersion))));
    QByteArrayList extensions;
    for (int index = 0; index < count; ++index) extensions << QByteArray(names[index]);
    // (the window system's own extensions Qt adds itself)
    instance->setExtensions(extensions);
    // FOREVERTAS_VK_VALIDATION: Vulkan's validation layer on the window's and
    // the module's device (its messages in the log)
    if (qEnvironmentVariableIsSet("FOREVERTAS_VK_VALIDATION")) {
        instance->setLayers({QByteArrayLiteral("VK_LAYER_KHRONOS_validation")});
    }
    if (!instance->create()) {
        vulkan.problem = Tr("In-game needs Vulkan, which could not start on this computer.");
        diagnostics::Log("in-game: the Vulkan instance could not be made (%d)", static_cast<int>(instance->errorCode()));
        delete instance;
        return false;
    }
    const char *const deviceExtensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    std::array<char, 1024> error{};
    FtrmVulkanDevice device{};
    if (!library.vulkanOpen(instance->vkInstance(), apiVersion, deviceExtensions, 1, &device, error.data(),
                            static_cast<int>(error.size()))) {
        vulkan.problem = Tr("In-game could not start on this computer's graphics card: %1")
                                 .arg(QString::fromUtf8(error.data()));
        diagnostics::Log("in-game: no device: %s", error.data());
        delete instance;
        return false;
    }
    VkPhysicalDeviceProperties properties{};
    instance->functions()->vkGetPhysicalDeviceProperties(static_cast<VkPhysicalDevice>(device.physicalDevice),
                                                         &properties);
    vulkan.driver = QStringLiteral("%1 (%2:%3, driver %4)")
                            .arg(QString::fromUtf8(properties.deviceName))
                            .arg(properties.vendorID, 4, 16, QLatin1Char('0'))
                            .arg(properties.deviceID, 4, 16, QLatin1Char('0'))
                            .arg(properties.driverVersion, 8, 16, QLatin1Char('0'));
    VkPhysicalDeviceMemoryProperties memory{};
    instance->functions()->vkGetPhysicalDeviceMemoryProperties(static_cast<VkPhysicalDevice>(device.physicalDevice),
                                                               &memory);
    for (std::uint32_t heap = 0u; heap < memory.memoryHeapCount; ++heap) {
        if ((memory.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0u) {
            vulkan.memory = std::max<std::uint64_t>(vulkan.memory, memory.memoryHeaps[heap].size);
        }
    }
    diagnostics::Log("in-game: Vulkan %u.%u on %s (queue family %u), %llu MiB", VK_API_VERSION_MAJOR(apiVersion),
                     VK_API_VERSION_MINOR(apiVersion), qUtf8Printable(vulkan.driver), device.queueFamily,
                     static_cast<unsigned long long>(vulkan.memory >> 20u));
    LockQueueInQt(instance, device);
    vulkan.instance = instance;
    vulkan.device = device;
    vulkan.ready = true;
    return true;
}

bool RenderModuleVulkanReady() {
    return Vulkan().ready;
}

bool RenderModuleCanPresent() {
    ModuleVulkan &vulkan = Vulkan();
    if (!vulkan.ready) return false;
    // (tests only: skip the check, as before it existed, to exercise the window's last-resort fallback)
    if (qEnvironmentVariableIsSet("FOREVERTAS_TEST_ASSUME_PRESENT")) return true;
    // A window that is never shown, made like the main window will be (same display, Vulkan surface): whether the
    // module's device can present there is known before the main window chooses how it draws.
    QWindow probe;
    probe.setSurfaceType(QSurface::VulkanSurface);
    probe.setVulkanInstance(vulkan.instance);
    probe.resize(16, 16);
    probe.create();
    const bool ok = probe.handle() != nullptr &&
                    vulkan.instance->supportsPresent(static_cast<VkPhysicalDevice>(vulkan.device.physicalDevice),
                                                     vulkan.device.queueFamily, &probe);
    probe.destroy();
    if (!ok) {
        // In-game is not offered (its frames are the window's textures); the window draws the default way.
        vulkan.problem = Tr("In-game's graphics card (%1) cannot show its picture in this window.")
                                 .arg(QString::fromUtf8(vulkan.device.name));
        vulkan.ready = false;
        diagnostics::Log("in-game: %s cannot present to the window: In-game is off, the window draws the default way",
                         vulkan.device.name);
    }
    return ok;
}

QString RenderModuleVulkanProblem() {
    return Vulkan().problem;
}

QString RenderModuleDriver() {
    return Vulkan().driver;
}

std::uint64_t RenderModuleDeviceMemory() {
    return Vulkan().memory;
}

bool UseRenderModuleDevice(QQuickWindow *window) {
    ModuleVulkan &vulkan = Vulkan();
    if (window == nullptr || !vulkan.ready) return false;
    const auto physical = static_cast<VkPhysicalDevice>(vulkan.device.physicalDevice);
    // (the instance before its native window exists, which it is made for)
    window->setVulkanInstance(vulkan.instance);
    window->create();
    // A window that does not draw with Vulkan (QT_QUICK_BACKEND=software set by the user) has no Vulkan surface to
    // ask about: Qt's check would pass the driver a null surface (a crash at start).
    if (window->surfaceType() != QSurface::VulkanSurface) {
        vulkan.problem = Tr("In-game needs the window to draw with Vulkan; it draws another way on this computer.");
        diagnostics::Log("in-game: the window does not draw with Vulkan (QT_QUICK_BACKEND=%s): In-game is off",
                         qUtf8Printable(qEnvironmentVariable("QT_QUICK_BACKEND")));
        return false;
    }
    if (!vulkan.instance->supportsPresent(physical, vulkan.device.queueFamily, window)) {
        vulkan.problem = Tr("In-game's graphics card (%1) cannot show its picture in this window.")
                                 .arg(QString::fromUtf8(vulkan.device.name));
        diagnostics::Log("in-game: %s cannot present to the window", vulkan.device.name);
        return false;
    }
    window->setGraphicsDevice(QQuickGraphicsDevice::fromDeviceObjects(
            physical, static_cast<VkDevice>(vulkan.device.device), static_cast<int>(vulkan.device.queueFamily),
            static_cast<int>(vulkan.device.queueIndex)));
    QObject::connect(window, &QQuickWindow::sceneGraphInvalidated, window, [window] { ReplaceLostDevice(window); },
                     Qt::DirectConnection);
    QObject::connect(window, &QQuickWindow::afterRendering, window, &HoldQueueForFrame, Qt::DirectConnection);
    QObject::connect(window, &QQuickWindow::afterFrameEnd, window, &ReleaseQueueAfterFrame, Qt::DirectConnection);
    vulkan.windows.insert(window);
    QObject::connect(window, &QObject::destroyed, [window] { Vulkan().windows.erase(window); });
    return true;
}

bool DrawsOnRenderModuleDevice(const QQuickWindow *window) {
    return Vulkan().windows.count(window) != 0;
}

void AssumeRenderModuleDeviceForTests(const QQuickWindow *window) {
    Vulkan().ready = true;
    Vulkan().windows.insert(window);
}

int RenderModuleDeviceGeneration() {
    return Generation().load();
}

RenderModuleDeviceEvents &RenderModuleDeviceEvents::Instance() {
    static RenderModuleDeviceEvents *events = new RenderModuleDeviceEvents();
    return *events;
}

QString RenderModuleCacheDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) +
           QStringLiteral("/render-module");
}

QString GameFolderProblem(const QString &packsDirectory) {
    QDir game(packsDirectory);
    if (packsDirectory.isEmpty() || !game.cdUp() || game.exists(QStringLiteral("GameData"))) return {};
    return QCoreApplication::translate(
                   "GameFolder",
                   "The Packs folder you picked (%1) isn't in the game's folder: there's no GameData folder beside "
                   "it. In-game and Simplified need it. Pick the Packs folder inside the folder the game is "
                   "installed in, with File > Set packs folder.")
            .arg(QDir::toNativeSeparators(packsDirectory));
}

std::vector<FtrmControl> RenderModuleControls(
        const std::vector<PhysicsSandboxInputEvent> &events) {
    std::vector<FtrmControl> controls;
    controls.reserve(events.size());
    for (const PhysicsSandboxInputEvent &event : events) {
        FtrmControl control{};
        control.timeMs = event.timeMs;
        switch (event.action) {
        case PhysicsSandboxInputAction::Accelerate:
            control.control = FTRM_ACCELERATE;
            break;
        case PhysicsSandboxInputAction::Brake:
            control.control = FTRM_BRAKE;
            break;
        case PhysicsSandboxInputAction::SteerLeft:
            control.control = FTRM_STEER_LEFT;
            break;
        case PhysicsSandboxInputAction::SteerRight:
            control.control = FTRM_STEER_RIGHT;
            break;
        case PhysicsSandboxInputAction::Steer:
            control.control = FTRM_STEER;
            break;
        case PhysicsSandboxInputAction::Gas:
            control.control = FTRM_GAS;
            break;
        case PhysicsSandboxInputAction::Respawn:
            control.control = FTRM_RESPAWN;
            break;
        case PhysicsSandboxInputAction::Horn:
            control.control = FTRM_HORN;
            break;
        case PhysicsSandboxInputAction::TMUnlimiterKey1:
            control.control = FTRM_TMUNLIMITER_KEY1;
            break;
        case PhysicsSandboxInputAction::TMUnlimiterKey2:
            control.control = FTRM_TMUNLIMITER_KEY2;
            break;
        default:
            // Race start and finish markers: the module's race knows them.
            continue;
        }
        if (event.value.kind == PhysicsSandboxInputValueKind::Analog) {
            control.value = static_cast<int>(event.value.analog);
        } else if (event.value.kind == PhysicsSandboxInputValueKind::Switch) {
            control.value = event.value.switchState !=
                                    PhysicsSandboxSwitchState::Released
                    ? 1
                    : 0;
        } else {
            control.value = 1;
        }
        controls.push_back(control);
    }
    return controls;
}

}  // namespace forevertas::viewer
