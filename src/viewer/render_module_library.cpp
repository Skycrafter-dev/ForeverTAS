#include "viewer/render_module_library.h"
#include "diagnostics/diagnostics_log.h"

#include <QCoreApplication>
#include <QDebug>
#include <QLibrary>
#include <QQuickGraphicsDevice>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QStringList>
#include <QVersionNumber>
#include <QVulkanFunctions>
#include <QVulkanInstance>

#include <array>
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
                continue;
            }
            const auto resolve = [module](const char *name) {
                return module->resolve(name);
            };
            const auto version = reinterpret_cast<FtrmApiVersionFunction>(resolve("ftrm_api_version"));
            const auto label = reinterpret_cast<FtrmModeLabelFunction>(resolve("ftrm_mode_label"));
            result.create = reinterpret_cast<FtrmCreateFunction>(resolve("ftrm_create"));
            result.prepare = reinterpret_cast<FtrmPrepareFunction>(resolve("ftrm_prepare"));
            result.upload = reinterpret_cast<FtrmUploadFunction>(resolve("ftrm_upload"));
            result.setControls = reinterpret_cast<FtrmSetControlsFunction>(resolve("ftrm_set_controls"));
            result.release = reinterpret_cast<FtrmReleaseFunction>(resolve("ftrm_release"));
            result.destroy = reinterpret_cast<FtrmDestroyFunction>(resolve("ftrm_destroy"));
            result.allowFloat64 = reinterpret_cast<FtrmAllowFloat64Function>(resolve("ftrm_allow_float64"));
            result.exportVideo = reinterpret_cast<FtrmExportVideoFunction>(resolve("ftrm_export_video"));
            result.carState = reinterpret_cast<FtrmCarStateFunction>(resolve("ftrm_car_state"));
            result.deviceNotice = reinterpret_cast<FtrmDeviceNoticeFunction>(resolve("ftrm_device_notice"));
            result.drawPixels = reinterpret_cast<FtrmDrawPixelsFunction>(resolve("ftrm_draw_pixels"));
            result.flatMapCreate = reinterpret_cast<FtrmFlatMapCreateFunction>(resolve("ftrm_flat_map_create"));
            result.flatMapMeshCount =
                    reinterpret_cast<FtrmFlatMapMeshCountFunction>(resolve("ftrm_flat_map_mesh_count"));
            result.flatMapMesh = reinterpret_cast<FtrmFlatMapMeshFunction>(resolve("ftrm_flat_map_mesh"));
            result.flatMapDestroy = reinterpret_cast<FtrmFlatMapDestroyFunction>(resolve("ftrm_flat_map_destroy"));
            result.vulkanInstanceExtensions = reinterpret_cast<FtrmVulkanInstanceExtensionsFunction>(
                    resolve("ftrm_vulkan_instance_extensions"));
            result.vulkanOpen = reinterpret_cast<FtrmVulkanOpenFunction>(resolve("ftrm_vulkan_open"));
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

namespace {

struct ModuleVulkan {
    // Never freed: the module's device, made on it, lasts the run (the
    // process ends with both; freeing it after the application object is
    // gone would crash).
    QVulkanInstance *instance = nullptr;
    FtrmVulkanDevice device{};
    bool ready = false;
    QString problem;
    QString driver;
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
    diagnostics::Log("in-game: Vulkan %u.%u on %s (queue family %u)", VK_API_VERSION_MAJOR(apiVersion),
                     VK_API_VERSION_MINOR(apiVersion), qUtf8Printable(vulkan.driver), device.queueFamily);
    vulkan.instance = instance;
    vulkan.device = device;
    vulkan.ready = true;
    return true;
}

bool RenderModuleVulkanReady() {
    return Vulkan().ready;
}

QString RenderModuleVulkanProblem() {
    return Vulkan().problem;
}

QString RenderModuleDriver() {
    return Vulkan().driver;
}

bool UseRenderModuleDevice(QQuickWindow *window) {
    ModuleVulkan &vulkan = Vulkan();
    if (window == nullptr || !vulkan.ready) return false;
    const auto physical = static_cast<VkPhysicalDevice>(vulkan.device.physicalDevice);
    // (the instance before its native window exists, which it is made for)
    window->setVulkanInstance(vulkan.instance);
    window->create();
    if (!vulkan.instance->supportsPresent(physical, vulkan.device.queueFamily, window)) {
        vulkan.problem = Tr("In-game's graphics card (%1) cannot show its picture in this window.")
                                 .arg(QString::fromUtf8(vulkan.device.name));
        diagnostics::Log("in-game: %s cannot present to the window", vulkan.device.name);
        return false;
    }
    window->setGraphicsDevice(QQuickGraphicsDevice::fromDeviceObjects(
            physical, static_cast<VkDevice>(vulkan.device.device), static_cast<int>(vulkan.device.queueFamily),
            static_cast<int>(vulkan.device.queueIndex)));
    QObject::connect(window, &QQuickWindow::afterRendering, window, &HoldQueueForFrame, Qt::DirectConnection);
    QObject::connect(window, &QQuickWindow::afterFrameEnd, window, &ReleaseQueueAfterFrame, Qt::DirectConnection);
    vulkan.windows.insert(window);
    QObject::connect(window, &QObject::destroyed, [window] { Vulkan().windows.erase(window); });
    return true;
}

bool DrawsOnRenderModuleDevice(const QQuickWindow *window) {
    return Vulkan().windows.count(window) != 0;
}

QString RenderModuleCacheDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) +
           QStringLiteral("/render-module");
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
