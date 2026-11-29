#include "viewer/render_module_library.h"
#include "diagnostics/diagnostics_log.h"

#include <QCoreApplication>
#include <QDebug>
#include <QLibrary>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QStandardPaths>
#include <QStringList>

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
            const auto version = reinterpret_cast<FtrmApiVersionFunction>(
                    resolve("ftrm_api_version"));
            const auto label = reinterpret_cast<FtrmModeLabelFunction>(
                    resolve("ftrm_mode_label"));
            result.create = reinterpret_cast<FtrmCreateFunction>(
                    resolve("ftrm_create"));
            result.prepare = reinterpret_cast<FtrmPrepareFunction>(
                    resolve("ftrm_prepare"));
            result.upload = reinterpret_cast<FtrmUploadFunction>(
                    resolve("ftrm_upload"));
            result.setControls = reinterpret_cast<FtrmSetControlsFunction>(
                    resolve("ftrm_set_controls"));
            result.render = reinterpret_cast<FtrmRenderFunction>(
                    resolve("ftrm_render"));
            result.release = reinterpret_cast<FtrmReleaseFunction>(
                    resolve("ftrm_release"));
            result.destroy = reinterpret_cast<FtrmDestroyFunction>(
                    resolve("ftrm_destroy"));
            result.exportVideo = reinterpret_cast<FtrmExportVideoFunction>(
                    resolve("ftrm_export_video"));
            result.carState = reinterpret_cast<FtrmCarStateFunction>(
                    resolve("ftrm_car_state"));
            result.openDevice = reinterpret_cast<FtrmOpenDeviceFunction>(
                    resolve("ftrm_open_device"));
            result.selectDevice = reinterpret_cast<FtrmSelectDeviceFunction>(
                    resolve("ftrm_select_device"));
            result.shareFrames = reinterpret_cast<FtrmShareFramesFunction>(
                    resolve("ftrm_share_frames"));
            result.drawShared = reinterpret_cast<FtrmDrawSharedFunction>(
                    resolve("ftrm_draw_shared"));
            result.frameReleased = reinterpret_cast<FtrmFrameReleasedFunction>(
                    resolve("ftrm_frame_released"));
            result.deviceNotice = reinterpret_cast<FtrmDeviceNoticeFunction>(
                    resolve("ftrm_device_notice"));
            result.drawPixels = reinterpret_cast<FtrmDrawPixelsFunction>(resolve("ftrm_draw_pixels"));
            result.version = version != nullptr ? version() : -1;
            const bool draws =
                    (result.version == 2 && result.render != nullptr) ||
                    (result.version == 3 && result.shareFrames != nullptr &&
                     result.drawShared != nullptr &&
                     result.frameReleased != nullptr);
            if (label == nullptr || !draws || result.create == nullptr ||
                result.prepare == nullptr || result.upload == nullptr ||
                result.setControls == nullptr ||
                result.release == nullptr || result.destroy == nullptr) {
                diagnostics::Log("render module %s: wrong version (%d)", qUtf8Printable(candidate),
                                 result.version);
                if (candidate == overridePath) {
                    qWarning() << "render module not loaded: wrong version";
                }
                module->unload();
                delete module;
                result = {};
                continue;
            }
            result.label = QString::fromUtf8(label());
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

RenderModuleOpenGlDevice &OpenGlDeviceIds() {
    static RenderModuleOpenGlDevice ids;
    return ids;
}

// Whether the current context imports memory and semaphores from other
// APIs, and which device it runs on.
bool ImportsSharedFrames(RenderModuleOpenGlDevice *ids) {
    QOpenGLContext *const context = QOpenGLContext::currentContext();
#if defined(Q_OS_WIN)
    const char *const handles[] = {"GL_EXT_memory_object_win32", "GL_EXT_semaphore_win32"};
#else
    const char *const handles[] = {"GL_EXT_memory_object_fd", "GL_EXT_semaphore_fd"};
#endif
    for (const char *extension : {"GL_EXT_memory_object", "GL_EXT_semaphore", handles[0], handles[1]}) {
        if (!context->hasExtension(extension)) {
            diagnostics::Log("render module: OpenGL lacks %s", extension);
            return false;
        }
    }
    using GetUnsignedBytev = void(QOPENGLF_APIENTRYP)(GLenum, GLubyte *);
    using GetUnsignedBytei = void(QOPENGLF_APIENTRYP)(GLenum, GLuint, GLubyte *);
    const auto getBytes = reinterpret_cast<GetUnsignedBytev>(
            context->getProcAddress("glGetUnsignedBytevEXT"));
    const auto getBytesIndexed = reinterpret_cast<GetUnsignedBytei>(
            context->getProcAddress("glGetUnsignedBytei_vEXT"));
    if (getBytes == nullptr || getBytesIndexed == nullptr) return false;
    constexpr GLenum kDeviceUuid = 0x9597;
    constexpr GLenum kDriverUuid = 0x9598;
    getBytes(kDriverUuid, ids->driver);
    getBytesIndexed(kDeviceUuid, 0, ids->device);
    ids->valid = true;
    return true;
}

}  // namespace

bool RenderModuleOpenGlUsable() {
    RenderModuleWorkerContext context;
    const RenderModuleLibrary &library = LoadedRenderModule();
    bool usable = context.makeCurrent();
    if (usable && library.sharesFrames()) {
        usable = ImportsSharedFrames(&OpenGlDeviceIds());
    }
    context.release();
    if (usable && library.openDevice != nullptr) {
        const RenderModuleOpenGlDevice &ids = OpenGlDeviceIds();
        const bool opened = library.openDevice(ids.device, ids.driver) != 0;
        diagnostics::Log("render module: device %s", opened ? "open" : "NOT open");
    }
    diagnostics::Log("render module: OpenGL context %s", usable ? "available" : "NOT available");
    return usable;
}

const RenderModuleOpenGlDevice &RenderModuleOpenGlDeviceIds() {
    return OpenGlDeviceIds();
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

RenderModuleWorkerContext::RenderModuleWorkerContext()
    : surface_(std::make_unique<QOffscreenSurface>()) {
    surface_->setFormat(QSurfaceFormat::defaultFormat());
    surface_->create();
}

RenderModuleWorkerContext::~RenderModuleWorkerContext() = default;

bool RenderModuleWorkerContext::makeCurrent() {
    if (!surface_->isValid()) {
        return false;
    }
    // The newest compatibility context first (it has compute shaders for
    // the light-map bake), then a plain 3.3 core one.
    for (const bool core : {false, true}) {
        QSurfaceFormat format = QSurfaceFormat::defaultFormat();
        if (core) {
            format.setVersion(3, 3);
            format.setProfile(QSurfaceFormat::CoreProfile);
        }
        auto context = std::make_unique<QOpenGLContext>();
        context->setFormat(format);
        if (!context->create() || !context->makeCurrent(surface_.get())) {
            continue;
        }
        const QSurfaceFormat actual = context->format();
        if (actual.majorVersion() > 3 ||
            (actual.majorVersion() == 3 && actual.minorVersion() >= 3)) {
            context_ = std::move(context);
            return true;
        }
        context->doneCurrent();
    }
    return false;
}

void RenderModuleWorkerContext::release() {
    if (context_ != nullptr) {
        context_->doneCurrent();
        context_.reset();
    }
}

}  // namespace forevertas::viewer
