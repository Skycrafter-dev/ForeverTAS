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

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QOpenGLExtraFunctions>
#include <QProcess>
#include <QTemporaryDir>

#include <array>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <vector>

#include "viewer/shared_frames_gl.h"

#if !defined(Q_OS_WIN)
#include <unistd.h>
#endif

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
            result.flatMapCreate = reinterpret_cast<FtrmFlatMapCreateFunction>(resolve("ftrm_flat_map_create"));
            result.flatMapMeshCount =
                    reinterpret_cast<FtrmFlatMapMeshCountFunction>(resolve("ftrm_flat_map_mesh_count"));
            result.flatMapMesh = reinterpret_cast<FtrmFlatMapMeshFunction>(resolve("ftrm_flat_map_mesh"));
            result.flatMapDestroy = reinterpret_cast<FtrmFlatMapDestroyFunction>(resolve("ftrm_flat_map_destroy"));
            result.gpuCount = reinterpret_cast<FtrmGpuCountFunction>(resolve("ftrm_gpu_count"));
            result.gpuInfo = reinterpret_cast<FtrmGpuInfoFunction>(resolve("ftrm_gpu_info"));
            result.shareTest = reinterpret_cast<FtrmShareTestFunction>(resolve("ftrm_share_test"));
            result.shareTestEnd = reinterpret_cast<FtrmShareTestEndFunction>(resolve("ftrm_share_test_end"));
            result.useGpu = reinterpret_cast<FtrmUseGpuFunction>(resolve("ftrm_use_gpu"));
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

namespace {
// What RenderModuleOpenGlUsable found (unset: it has not run).
std::optional<bool> &OpenGlSharing() {
    static std::optional<bool> usable;
    return usable;
}
QString &SharingProblem() {
    static QString problem;
    return problem;
}
int &CheckedGpu() {
    static int gpu = 0;
    return gpu;
}

QString Hex(const unsigned char *bytes, int count) {
    return QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(bytes), count).toHex());
}

// What OpenGL says of the GPU it runs on, for the log.
QString OpenGlGpuText(QOpenGLContext *context) {
    QOpenGLFunctions *const f = context->functions();
    QString text = QString::fromLatin1(reinterpret_cast<const char *>(f->glGetString(GL_RENDERER)));
    using GetUnsignedBytev = void(QOPENGLF_APIENTRYP)(GLenum, GLubyte *);
    using GetUnsignedBytei = void(QOPENGLF_APIENTRYP)(GLenum, GLuint, GLubyte *);
    const auto getBytes = reinterpret_cast<GetUnsignedBytev>(context->getProcAddress("glGetUnsignedBytevEXT"));
    const auto getBytesIndexed =
            reinterpret_cast<GetUnsignedBytei>(context->getProcAddress("glGetUnsignedBytei_vEXT"));
    while (f->glGetError() != GL_NO_ERROR) {
    }
    GLint uuids = 0;
    f->glGetIntegerv(0x9596, &uuids);  // GL_NUM_DEVICE_UUIDS_EXT
    text += QStringLiteral("; %1 device UUID(s)").arg(uuids);
    for (GLint index = 0; getBytesIndexed != nullptr && index < uuids && index < 8; ++index) {
        GLubyte uuid[16] = {};
        getBytesIndexed(0x9597, static_cast<GLuint>(index), uuid);  // GL_DEVICE_UUID_EXT
        text += QLatin1Char(' ') + Hex(uuid, 16);
    }
#if defined(Q_OS_WIN)
    if (getBytes != nullptr) {
        GLubyte luid[8] = {};
        getBytes(0x9599, luid);  // GL_DEVICE_LUID_EXT
        GLint nodeMask = 0;
        f->glGetIntegerv(0x959A, &nodeMask);  // GL_DEVICE_NODE_MASK_EXT
        text += QStringLiteral("; LUID %1, node mask %2").arg(Hex(luid, 8)).arg(nodeMask);
    }
#else
    static_cast<void>(getBytes);
#endif
    while (f->glGetError() != GL_NO_ERROR) {
    }
    return text;
}

void CloseSharedHandle(long long handle, int handleType) {
#if defined(Q_OS_WIN)
    if (handleType != FTRM_HANDLE_OPAQUE_WIN32_KMT) CloseHandle(reinterpret_cast<void *>(static_cast<std::intptr_t>(handle)));
#else
    static_cast<void>(handleType);
    ::close(static_cast<int>(handle));
#endif
}

// Imports a test frame as the In-game view imports its frames, and reads
// it back: whether every point read is the colour the GPU wrote. The detail
// has OpenGL's error after each step.
bool ReadTestFrame(QOpenGLContext *context, const FtrmSharedFrames &frame, const unsigned char rgba[4],
                   QString *detail) {
    SharedFramesGl gl;
    if (!gl.load(context)) {
        for (const long long handle : {frame.memory[0], frame.ready[0], frame.released[0]})
            CloseSharedHandle(handle, frame.handleType);
        *detail = QStringLiteral("OpenGL lacks the import functions");
        return false;
    }
    QOpenGLExtraFunctions *const f = context->extraFunctions();
    while (f->glGetError() != GL_NO_ERROR) {
    }
    QStringList steps;
    bool clean = true;
    const auto step = [&](const char *name) {
        const GLenum error = f->glGetError();
        if (error != GL_NO_ERROR) {
            clean = false;
            steps.push_back(QStringLiteral("%1 0x%2").arg(QLatin1String(name)).arg(error, 0, 16));
        }
    };
    GLuint memory = 0u;
    GLuint texture = 0u;
    GLuint ready = 0u;
    GLuint framebuffer = 0u;
    gl.createMemoryObjects(1, &memory);
    const GLint dedicated = GL_TRUE;
    gl.memoryObjectParameteriv(memory, SharedFramesGl::kDedicatedMemory, &dedicated);
    step("memory object");
    gl.importMemory(memory, frame.memorySize, frame.memory[0], frame.handleType);
    step("memory import");
    f->glGenTextures(1, &texture);
    f->glBindTexture(GL_TEXTURE_2D, texture);
    f->glTexParameteri(GL_TEXTURE_2D, SharedFramesGl::kTextureTiling, SharedFramesGl::kOptimalTiling);
    step("tiling");
    gl.texStorageMem2D(GL_TEXTURE_2D, 1, GL_RGBA8, frame.width, frame.height, memory, 0);
    step("texture storage");
    gl.genSemaphores(1, &ready);
    gl.importSemaphore(ready, frame.ready[0], frame.handleType);
    step("semaphore import");
    CloseSharedHandle(frame.released[0], frame.handleType);  // (the test frame is not handed back)
    const GLenum layout = SharedFramesGl::kLayoutShaderReadOnly;
    gl.waitSemaphore(ready, 0, nullptr, 1, &texture, &layout);
    step("wait");
    f->glGenFramebuffers(1, &framebuffer);
    f->glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    f->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    const GLenum status = f->glCheckFramebufferStatus(GL_FRAMEBUFFER);
    const int points[3][2] = {{1, 1}, {frame.width / 2, frame.height / 2}, {frame.width - 2, frame.height - 2}};
    bool arrived = status == GL_FRAMEBUFFER_COMPLETE;
    QStringList read;
    for (const auto &point : points) {
        GLubyte pixel[4] = {};
        if (status == GL_FRAMEBUFFER_COMPLETE) {
            f->glReadPixels(point[0], point[1], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        }
        read.push_back(QStringLiteral("%1 %2 %3 %4").arg(pixel[0]).arg(pixel[1]).arg(pixel[2]).arg(pixel[3]));
        for (int c = 0; c < 4; ++c) arrived = arrived && std::abs(int(pixel[c]) - int(rgba[c])) <= 2;
    }
    step("read");
    f->glBindFramebuffer(GL_FRAMEBUFFER, 0);
    f->glDeleteFramebuffers(1, &framebuffer);
    f->glDeleteTextures(1, &texture);
    gl.deleteSemaphores(1, &ready);
    gl.deleteMemoryObjects(1, &memory);
    f->glFinish();
    *detail = QStringLiteral("wrote %1 %2 %3 %4, read %5; OpenGL errors: %6")
                      .arg(rgba[0]).arg(rgba[1]).arg(rgba[2]).arg(rgba[3])
                      .arg(read.join(QStringLiteral(" | ")))
                      .arg(steps.isEmpty() ? QStringLiteral("none") : steps.join(QStringLiteral(", ")));
    if (status != GL_FRAMEBUFFER_COMPLETE) *detail += QStringLiteral("; framebuffer 0x%1").arg(status, 0, 16);
    return arrived && clean;
}

// How the module's frames can be shared (FTRM_HANDLE_*): NT handles first;
// some NVIDIA drivers' OpenGL refuses them (GL_OUT_OF_MEMORY on import)
// and imports only the older KMT handles.
struct ShareVariant {
    int handleType;
    const char *name;
};
const std::vector<ShareVariant> &ShareVariants() {
    static const std::vector<ShareVariant> variants{
#if defined(Q_OS_WIN)
            {FTRM_HANDLE_OPAQUE_WIN32, "NT handles"},
            {FTRM_HANDLE_OPAQUE_WIN32_KMT, "KMT handles"},
#else
            {FTRM_HANDLE_OPAQUE_FD, "fds"},
#endif
    };
    return variants;
}

// One way of sharing on one GPU: a test frame of a known colour read back
// in an OpenGL context of this process (made while the GPU's device exists,
// as the window's will be). The detail says what OpenGL did.
bool TestShareVariant(const RenderModuleLibrary &library, int gpu, int handleType, QString *detail) {
    const unsigned char colour[4] = {37, 142, 201, 255};
    std::array<char, 1024> error{};
    FtrmSharedFrames frame{};
    FtrmShareTest *test = library.shareTest(gpu, 64, 64, colour, handleType, &frame, error.data(), int(error.size()));
    if (test == nullptr) {
        *detail = QStringLiteral("no test frame: %1").arg(QString::fromUtf8(error.data()));
        return false;
    }
    bool arrived = false;
    {
        RenderModuleWorkerContext context;
        if (context.makeCurrent()) {
            arrived = ReadTestFrame(QOpenGLContext::currentContext(), frame, colour, detail);
            context.release();
        } else {
            *detail = QStringLiteral("no OpenGL context");
            for (const long long handle : {frame.memory[0], frame.ready[0], frame.released[0]})
                CloseSharedHandle(handle, frame.handleType);
        }
    }
    library.shareTestEnd(test);
    return arrived;
}

// The same in a process of its own (ForeverTAS --in-game-check): a graphics
// driver that crashes on importing or waiting takes only that one down.
bool TestShareVariantApart(int gpu, int handleType, QString *detail) {
    QTemporaryDir directory;
    const QString resultPath = directory.path() + QStringLiteral("/result.txt");
    QProcess check;
    check.setProgram(QCoreApplication::applicationFilePath());
    check.setArguments({QStringLiteral("--in-game-check"), QString::number(gpu), QString::number(handleType),
                        resultPath});
    check.setProcessChannelMode(QProcess::ForwardedChannels);
    check.start();
    if (!check.waitForStarted(10000)) {
        *detail = QStringLiteral("the check could not start: %1").arg(check.errorString());
        return false;
    }
    if (!check.waitForFinished(30000)) {
        check.kill();
        check.waitForFinished(5000);
        *detail = QStringLiteral("the graphics driver hung (no answer in 30 s)");
        return false;
    }
    QFile result(resultPath);
    const QString written = result.open(QIODevice::ReadOnly) ? QString::fromUtf8(result.readAll()).trimmed() : QString();
    if (check.exitStatus() == QProcess::CrashExit || (check.exitCode() != 0 && check.exitCode() != 1)) {
        *detail = QStringLiteral("the graphics driver crashed (exit code 0x%1)%2")
                          .arg(static_cast<quint32>(check.exitCode()), 0, 16)
                          .arg(written.isEmpty() ? QString() : QStringLiteral(" after: ") + written);
        return false;
    }
    *detail = written.isEmpty() ? QStringLiteral("no result") : written;
    return check.exitCode() == 0;
}

// What the check found before, for this OpenGL driver, module and
// ForeverTAS (it runs again when one of them changes): "<gpu> <handle
// type>", "none", or empty when unknown.
QString CheckFingerprint(QOpenGLContext *context, const RenderModuleOpenGlDevice &ids) {
    QOpenGLFunctions *const f = context->functions();
    const auto text = [f](GLenum name) {
        return QString::fromLatin1(reinterpret_cast<const char *>(f->glGetString(name)));
    };
    const QFileInfo module(LoadedRenderModule().path);
    return QStringList{text(GL_VENDOR), text(GL_RENDERER), text(GL_VERSION), Hex(ids.device, 16), Hex(ids.driver, 16),
                       module.fileName(), QString::number(module.size()),
                       QString::number(module.lastModified().toSecsSinceEpoch()),
                       QCoreApplication::applicationVersion()}
            .join(QLatin1Char('|'));
}
QString CheckCachePath() {
    return RenderModuleCacheDirectory() + QStringLiteral("/in-game-check.txt");
}
QString CachedCheck(const QString &fingerprint) {
    QFile file(CheckCachePath());
    if (!file.open(QIODevice::ReadOnly)) return {};
    const QStringList lines = QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'));
    return lines.size() >= 2 && lines[0] == fingerprint ? lines[1].trimmed() : QString();
}
void CacheCheck(const QString &fingerprint, const QString &result) {
    QDir().mkpath(RenderModuleCacheDirectory());
    QFile file(CheckCachePath());
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) file.write((fingerprint + '\n' + result + '\n').toUtf8());
}

// Which GPU's frames this computer's OpenGL reads, and shared how: each
// GPU in turn (those OpenGL names first), each way of sharing in turn, a
// frame of a known colour read back in a process of its own. Whether one
// arrived.
bool CheckGpus(const RenderModuleLibrary &library, const RenderModuleOpenGlDevice &ids, int *chosenGpu,
               const ShareVariant **chosenVariant) {
    const int count = library.gpuCount();
    std::vector<int> order;
    for (int pass = 0; pass < 2; ++pass) {
        for (int gpu = 1; gpu <= count; ++gpu) {
            FtrmGpuInfo info{};
            if (!library.gpuInfo(gpu, &info) || info.software != 0) continue;
            const bool named = ids.valid && std::memcmp(info.deviceUuid, ids.device, 16) == 0 &&
                    std::memcmp(info.driverUuid, ids.driver, 16) == 0;
            if (named == (pass == 0)) order.push_back(gpu);
        }
    }
    for (const int gpu : order) {
        FtrmGpuInfo info{};
        library.gpuInfo(gpu, &info);
        const bool named = ids.valid && std::memcmp(info.deviceUuid, ids.device, 16) == 0;
        diagnostics::Log("in-game check: GPU %d, %s (UUID %s%s, LUID %s, node mask %u)", gpu, info.name,
                         qUtf8Printable(Hex(info.deviceUuid, 16)), named ? ", OpenGL's" : "",
                         qUtf8Printable(info.luidValid != 0 ? Hex(info.luid, 8) : QStringLiteral("none")),
                         info.nodeMask);
        for (const ShareVariant &variant : ShareVariants()) {
            QString detail;
            const bool arrived = TestShareVariantApart(gpu, variant.handleType, &detail);
            diagnostics::Log("in-game check: GPU %d, %s: frames %s (%s)", gpu, variant.name,
                             arrived ? "arrive" : "DO NOT arrive", qUtf8Printable(detail));
            if (arrived) {
                *chosenGpu = gpu;
                *chosenVariant = &variant;
                return true;
            }
        }
    }
    return false;
}
}  // namespace

int RunRenderModuleShareCheck(int gpu, int handleType, const QString &resultPath) {
#if defined(Q_OS_WIN)
    // a crash here ends this process quietly (the app reads the exit code)
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#endif
    const RenderModuleLibrary &library = LoadedRenderModule();
    QFile result(resultPath);
    const auto write = [&result](const QString &text) {
        if (!result.isOpen() && !result.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
        result.write(text.toUtf8());
        result.flush();
    };
    if (!library.loaded || !library.testsGpus()) {
        write(QStringLiteral("no render module that checks GPUs"));
        return 1;
    }
    write(QStringLiteral("importing and reading the test frame"));  // (left as it is if the driver crashes)
    result.close();
    QString detail;
    const bool arrived = TestShareVariant(library, gpu, handleType, &detail);
    write(detail);
    return arrived ? 0 : 1;
}

bool RenderModuleSharesWithOpenGl() {
    return OpenGlSharing().value_or(true);
}

QString RenderModuleSharingProblem() {
    return SharingProblem();
}

int RenderModuleCheckedGpu() {
    return CheckedGpu();
}

bool RenderModuleOpenGlUsable() {
    RenderModuleWorkerContext context;
    const RenderModuleLibrary &library = LoadedRenderModule();
    bool usable = context.makeCurrent();
    QString fingerprint;
    if (usable && library.sharesFrames()) {
        usable = ImportsSharedFrames(&OpenGlDeviceIds());
        diagnostics::Log("in-game check: OpenGL: %s", qUtf8Printable(OpenGlGpuText(QOpenGLContext::currentContext())));
        fingerprint = CheckFingerprint(QOpenGLContext::currentContext(), OpenGlDeviceIds());
        if (!usable) {
            SharingProblem() = QCoreApplication::translate(
                    "RenderModule", "In-game can't show its picture here: this computer's OpenGL can't take "
                                    "frames from the graphics card's Vulkan.");
        }
    }
    context.release();
    if (usable && library.sharesFrames() && library.testsGpus()) {
        int gpu = 0;
        const ShareVariant *variant = nullptr;
        // (known from an earlier start with this driver and module)
        const QStringList cached = CachedCheck(fingerprint).split(QLatin1Char(' '), Qt::SkipEmptyParts);
        bool found = false;
        if (cached.size() == 2) {
            gpu = cached[0].toInt();
            for (const ShareVariant &known : ShareVariants())
                if (known.handleType == cached[1].toInt()) variant = &known;
            found = gpu > 0 && variant != nullptr;
            diagnostics::Log("in-game check: as found before with this driver: %s",
                             found ? qUtf8Printable(QStringLiteral("GPU %1, %2").arg(gpu).arg(QLatin1String(variant->name)))
                                   : "no way works");
        } else if (cached.size() == 1 && cached[0] == QLatin1String("none")) {
            diagnostics::Log("in-game check: as found before with this driver: no way works");
        } else {
            found = CheckGpus(library, OpenGlDeviceIds(), &gpu, &variant);
            CacheCheck(fingerprint, found ? QStringLiteral("%1 %2").arg(gpu).arg(variant->handleType)
                                          : QStringLiteral("none"));
        }
        if (found && library.useGpu(gpu, variant->handleType) != 0) {
            CheckedGpu() = gpu;
            diagnostics::Log("render module: device open (GPU %d, %s: its frames arrive)", gpu, variant->name);
        } else {
            usable = false;
            SharingProblem() = QCoreApplication::translate(
                    "RenderModule", "In-game can't show its picture here: no graphics card's frames reach "
                                    "the window. Help > Open log folder has the details for a report.");
            diagnostics::Log("render module: no GPU's frames arrive in OpenGL");
        }
    } else if (usable && library.openDevice != nullptr) {
        const RenderModuleOpenGlDevice &ids = OpenGlDeviceIds();
        const bool opened = library.openDevice(ids.device, ids.driver) != 0;
        diagnostics::Log("render module: device %s", opened ? "open" : "NOT open");
    }
    diagnostics::Log("render module: OpenGL context %s", usable ? "available" : "NOT available");
    OpenGlSharing() = usable;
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
