#include "viewer/render_module_view.h"
#include "diagnostics/diagnostics_log.h"

#include "viewer/race_viewer_controller.h"
#include "viewer/render_module_library.h"
#include "viewer/return_freed_memory.h"

#include <QOpenGLContext>
#include <QOpenGLExtraFunctions>
#include <QQuickWindow>
#include <QRunnable>
#include <QSGRendererInterface>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QSGTextureProvider>
#include <QtQuick/qsgtexture_platform.h>
#include <QThread>
#include <QTimer>
#include <QtMath>
#include <rhi/qrhi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <type_traits>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#ifndef GL_FRAMEBUFFER_SRGB
#define GL_FRAMEBUFFER_SRGB 0x8DB9
#endif
#ifndef GL_PRIMITIVE_RESTART
#define GL_PRIMITIVE_RESTART 0x8F9D
#endif
#ifndef GL_PRIMITIVE_RESTART_FIXED_INDEX
#define GL_PRIMITIVE_RESTART_FIXED_INDEX 0x8D69
#endif
#ifndef GL_PROGRAM_POINT_SIZE
#define GL_PROGRAM_POINT_SIZE 0x8642
#endif
#ifndef GL_TEXTURE_CUBE_MAP_SEAMLESS
#define GL_TEXTURE_CUBE_MAP_SEAMLESS 0x884F
#endif
#ifndef GL_CLIP_DISTANCE0
#define GL_CLIP_DISTANCE0 0x3000
#endif
#ifndef GL_MULTISAMPLE
#define GL_MULTISAMPLE 0x809D
#endif

namespace forevertas::viewer {
namespace {

// The OpenGL state a module may leave changed that Qt does not set again
// itself after external commands.
class SavedGlState {
public:
    explicit SavedGlState(QOpenGLExtraFunctions *gl) : gl_(gl) {
        for (std::size_t index = 0; index < kCaps.size(); ++index) {
            enabled_[index] = gl_->glIsEnabled(kCaps[index]);
        }
        gl_->glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vertexArray_);
        gl_->glGetIntegerv(GL_ACTIVE_TEXTURE, &activeTexture_);
        gl_->glGetIntegerv(GL_PACK_ALIGNMENT, &packAlignment_);
        gl_->glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpackAlignment_);
        gl_->glGetIntegerv(GL_UNPACK_ROW_LENGTH, &unpackRowLength_);
        while (gl_->glGetError() != GL_NO_ERROR) {
        }
    }

    ~SavedGlState() {
        for (std::size_t index = 0; index < kCaps.size(); ++index) {
            if (enabled_[index]) {
                gl_->glEnable(kCaps[index]);
            } else {
                gl_->glDisable(kCaps[index]);
            }
        }
        gl_->glBindVertexArray(static_cast<GLuint>(vertexArray_));
        gl_->glActiveTexture(static_cast<GLenum>(activeTexture_));
        gl_->glPixelStorei(GL_PACK_ALIGNMENT, packAlignment_);
        gl_->glPixelStorei(GL_UNPACK_ALIGNMENT, unpackAlignment_);
        gl_->glPixelStorei(GL_UNPACK_ROW_LENGTH, unpackRowLength_);
        gl_->glUseProgram(0);
        while (gl_->glGetError() != GL_NO_ERROR) {
        }
    }

private:
    static constexpr std::array<GLenum, 11> kCaps{
            GL_FRAMEBUFFER_SRGB, GL_PRIMITIVE_RESTART,
            GL_PRIMITIVE_RESTART_FIXED_INDEX, GL_POLYGON_OFFSET_FILL,
            GL_SAMPLE_ALPHA_TO_COVERAGE, GL_PROGRAM_POINT_SIZE,
            GL_TEXTURE_CUBE_MAP_SEAMLESS, GL_CLIP_DISTANCE0, GL_MULTISAMPLE,
            GL_DITHER, GL_SCISSOR_TEST};

    QOpenGLExtraFunctions *gl_;
    std::array<GLboolean, kCaps.size()> enabled_{};
    GLint vertexArray_ = 0;
    GLint activeTexture_ = GL_TEXTURE0;
    GLint packAlignment_ = 4;
    GLint unpackAlignment_ = 4;
    GLint unpackRowLength_ = 0;
};

bool SameFrame(const FtrmFrame &a, const FtrmFrame &b) {
    return std::memcmp(&a.camera, &b.camera, sizeof a.camera) == 0 &&
           a.raceTimeMs == b.raceTimeMs && a.showCar == b.showCar;
}

QString ErrorText(const std::array<char, 1024> &error,
                  const QString &fallback) {
    const QString text = QString::fromUtf8(error.data());
    return text.isEmpty() ? fallback : text;
}

// The OpenGL that imports a module's shared frames (GL_EXT_memory_object,
// GL_EXT_semaphore).
struct SharedFramesGl {
    using CreateMemoryObjects = void(QOPENGLF_APIENTRYP)(GLsizei, GLuint *);
    using DeleteMemoryObjects = void(QOPENGLF_APIENTRYP)(GLsizei, const GLuint *);
    using MemoryObjectParameteriv = void(QOPENGLF_APIENTRYP)(GLuint, GLenum, const GLint *);
    using ImportMemoryFd = void(QOPENGLF_APIENTRYP)(GLuint, quint64, GLenum, GLint);
    using ImportMemoryWin32Handle = void(QOPENGLF_APIENTRYP)(GLuint, quint64, GLenum, void *);
    using TexStorageMem2D = void(QOPENGLF_APIENTRYP)(GLenum, GLsizei, GLenum, GLsizei, GLsizei,
                                                    GLuint, quint64);
    using GenSemaphores = void(QOPENGLF_APIENTRYP)(GLsizei, GLuint *);
    using DeleteSemaphores = void(QOPENGLF_APIENTRYP)(GLsizei, const GLuint *);
    using ImportSemaphoreFd = void(QOPENGLF_APIENTRYP)(GLuint, GLenum, GLint);
    using ImportSemaphoreWin32Handle = void(QOPENGLF_APIENTRYP)(GLuint, GLenum, void *);
    using Semaphore = void(QOPENGLF_APIENTRYP)(GLuint, GLuint, const GLuint *, GLuint,
                                              const GLuint *, const GLenum *);

    static constexpr GLenum kTextureTiling = 0x9580;
    static constexpr GLenum kOptimalTiling = 0x9584;
    static constexpr GLenum kDedicatedMemory = 0x9581;
#if defined(Q_OS_WIN)
    static constexpr GLenum kHandleOpaqueWin32 = 0x9587;
#else
    static constexpr GLenum kHandleOpaqueFd = 0x9586;
#endif
    static constexpr GLenum kLayoutShaderReadOnly = 0x9591;

    CreateMemoryObjects createMemoryObjects = nullptr;
    DeleteMemoryObjects deleteMemoryObjects = nullptr;
    MemoryObjectParameteriv memoryObjectParameteriv = nullptr;
    ImportMemoryFd importMemoryFd = nullptr;
    ImportMemoryWin32Handle importMemoryWin32Handle = nullptr;
    TexStorageMem2D texStorageMem2D = nullptr;
    GenSemaphores genSemaphores = nullptr;
    DeleteSemaphores deleteSemaphores = nullptr;
    ImportSemaphoreFd importSemaphoreFd = nullptr;
    ImportSemaphoreWin32Handle importSemaphoreWin32Handle = nullptr;
    Semaphore waitSemaphore = nullptr;
    Semaphore signalSemaphore = nullptr;

    bool load(QOpenGLContext *context) {
        const auto get = [context](auto &function, const char *name) {
            function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(
                    context->getProcAddress(name));
            return function != nullptr;
        };
        bool ok = get(createMemoryObjects, "glCreateMemoryObjectsEXT") &&
                  get(deleteMemoryObjects, "glDeleteMemoryObjectsEXT") &&
                  get(memoryObjectParameteriv, "glMemoryObjectParameterivEXT") &&
                  get(texStorageMem2D, "glTexStorageMem2DEXT") &&
                  get(genSemaphores, "glGenSemaphoresEXT") &&
                  get(deleteSemaphores, "glDeleteSemaphoresEXT") &&
                  get(waitSemaphore, "glWaitSemaphoreEXT") &&
                  get(signalSemaphore, "glSignalSemaphoreEXT");
#if defined(Q_OS_WIN)
        ok = ok && get(importMemoryWin32Handle, "glImportMemoryWin32HandleEXT") &&
             get(importSemaphoreWin32Handle, "glImportSemaphoreWin32HandleEXT");
#else
        ok = ok && get(importMemoryFd, "glImportMemoryFdEXT") &&
             get(importSemaphoreFd, "glImportSemaphoreFdEXT");
#endif
        return ok;
    }

    // Imports a handle of the module's (FtrmSharedFrames), which then
    // belongs to OpenGL (an fd) or is closed (an NT handle).
    void importMemory(GLuint memory, quint64 size, long long handle) const {
#if defined(Q_OS_WIN)
        void *const nt = reinterpret_cast<void *>(static_cast<std::intptr_t>(handle));
        importMemoryWin32Handle(memory, size, kHandleOpaqueWin32, nt);
        CloseHandle(nt);
#else
        importMemoryFd(memory, size, kHandleOpaqueFd, static_cast<GLint>(handle));
#endif
    }
    void importSemaphore(GLuint semaphore, long long handle) const {
#if defined(Q_OS_WIN)
        void *const nt = reinterpret_cast<void *>(static_cast<std::intptr_t>(handle));
        importSemaphoreWin32Handle(semaphore, kHandleOpaqueWin32, nt);
        CloseHandle(nt);
#else
        importSemaphoreFd(semaphore, kHandleOpaqueFd, static_cast<GLint>(handle));
#endif
    }
};

}  // namespace

// The render thread's side: the module, the frame it draws next, and the
// texture it draws into. Every call into the module after its load happens
// here, in beforeRendering, with Qt's OpenGL context current.
// Whether the module's frames reach the window through memory: it does not
// draw with OpenGL (Direct3D on Windows when OpenGL cannot import them), or
// FOREVERTAS_MODULE_PIXELS=1 asks for it.
// Set once a shared frame reached OpenGL empty (seen on Windows with an
// NVIDIA RTX 4060: every imported pixel reads 0 0 0 0 although the module
// draws): from then on the frames are copied through memory.
static std::atomic<bool> sharedFramesEmpty{false};

bool RenderModuleCopiesFrames(QQuickWindow *window) {
    if (LoadedRenderModule().drawPixels == nullptr) return false;
    if (sharedFramesEmpty.load()) return true;
    if (qEnvironmentVariableIntValue("FOREVERTAS_MODULE_PIXELS") != 0) return true;
    return window != nullptr && window->rendererInterface() != nullptr &&
            window->rendererInterface()->graphicsApi() != QSGRendererInterface::OpenGL;
}

class RenderModuleRenderer : public QSGTextureProvider {
    Q_OBJECT

public:
    explicit RenderModuleRenderer(QQuickWindow *window)
        : window_(window), pixels_(RenderModuleCopiesFrames(window)) {
        if (pixels_) diagnostics::Log("render module: frames copied through memory (the window does not draw with OpenGL)");
    }

    ~RenderModuleRenderer() override {
        // Runs on the render thread with the context current.
        QOpenGLContext *const context = QOpenGLContext::currentContext();
        QOpenGLExtraFunctions *const gl =
                context != nullptr ? context->extraFunctions() : nullptr;
        if (gl != nullptr) {
            deleteFramebuffers(gl);
            deleteSharedFrames(gl);
        }
        const RenderModuleLibrary &library = LoadedRenderModule();
        if (incoming_ != nullptr) {
            library.destroy(incoming_);
        }
        // Without its context a version 2 module cannot free its OpenGL
        // objects; the context is going anyway. Version 3 modules need none.
        if (module_ != nullptr && (gl != nullptr || library.sharesFrames())) {
            library.release(module_);
            library.destroy(module_);
        }
        texture_.reset();
        // (a texture from createTextureFromRhiTexture went with texture_)
        if (!textureOwnsRhiTexture_) delete rhiTexture_;
    }

    QSGTexture *texture() const override { return texture_.get(); }

    // --- Called in sync, with the GUI thread blocked.

    // Render thread: the module shown goes before the next one is made. The
    // render module cannot release a module while another lives: its
    // ftrm_release crashed (or hung) in vkDestroyDevice when a map was
    // opened with the In-game view on.
    void dropModule() {
        if (module_ == nullptr) return;
        const RenderModuleLibrary &library = LoadedRenderModule();
        QOpenGLContext *const context = QOpenGLContext::currentContext();
        if (!pixels_ && context != nullptr) deleteSharedFrames(context->extraFunctions());
        library.release(module_);
        library.destroy(module_);
        module_ = nullptr;
    }

    void takeModule(FtrmModule *module, quint64 source) {
        if (incoming_ != nullptr) {
            LoadedRenderModule().destroy(incoming_);
        }
        incoming_ = module;
        incomingSource_ = source;
    }

    void setFrame(bool drawing, const FtrmFrame &frame, const QSize &size,
                  const std::vector<FtrmControl> &controls,
                  quint64 controlsRevision) {
        // Drawn again only when something it shows changed.
        if (drawing && !drawing_) {
            dirty_ = true;
        }
        drawing_ = drawing;
        if (!SameFrame(frame, frame_)) {
            frame_ = frame;
            dirty_ = true;
        }
        if (controlsRevision != controlsRevision_) {
            controls_ = controls;
            controlsRevision_ = controlsRevision;
            controlsSent_ = false;
            dirty_ = true;
        }
        if (drawing && size != size_ && !size.isEmpty()) {
            resizeTexture(size);
            dirty_ = true;
        }
    }

    // --- Called on the render thread.

    void render() {
        if (switchToPixels_) {
            switchToPixels_ = false;
            QOpenGLContext *const context = QOpenGLContext::currentContext();
            if (context != nullptr) {
                QOpenGLExtraFunctions *const gl = context->extraFunctions();
                deleteSharedFrames(gl);
                deleteFramebuffers(gl);
            }
            pixels_ = true;
            if (!size_.isEmpty()) resizeTexture(size_);
            dirty_ = true;
            diagnostics::Log("render module: frames copied through memory");
        }
        if (pixels_) {
            renderPixels();
            return;
        }
        if (!drawing_ || (!dirty_ && incoming_ == nullptr) ||
            rhiTexture_ == nullptr) {
            return;
        }
        QOpenGLContext *const context = QOpenGLContext::currentContext();
        if (context == nullptr) {
            return;
        }
        QOpenGLExtraFunctions *const gl = context->extraFunctions();
        const RenderModuleLibrary &library = LoadedRenderModule();
        std::array<char, 1024> error{};

        window_->beginExternalCommands();
        {
            const SavedGlState saved(gl);
            if (incoming_ != nullptr) {
                upload(gl, library, &error);
            }
            if (module_ != nullptr && dirty_) {
                if (!controlsSent_) {
                    library.setControls(module_, controls_.data(),
                                        static_cast<int>(controls_.size()));
                    controlsSent_ = true;
                }
                draw(gl, library, &error);
            }
        }
        window_->endExternalCommands();
        dirty_ = false;
    }

    // Without OpenGL: the module draws into memory (ftrm_draw_pixels), and
    // the frame goes up to the texture with the window's own API.
    void renderPixels() {
        const RenderModuleLibrary &library = LoadedRenderModule();
        if (incoming_ != nullptr) {
            FtrmModule *const module = incoming_;
            const quint64 source = incomingSource_;
            incoming_ = nullptr;
            if (module_ != nullptr) {
                library.release(module_);
                library.destroy(module_);
                module_ = nullptr;
            }
            std::array<char, 1024> error{};
            if (!library.upload(module, error.data(), static_cast<int>(error.size()))) {
                library.release(module);
                library.destroy(module);
                emit uploaded(source, ErrorText(error, tr("The map could not be loaded.")), QString());
            } else {
                module_ = module;
                source_ = source;
                controlsSent_ = false;
                dirty_ = true;
                const char *notice = library.deviceNotice != nullptr ? library.deviceNotice(module_) : nullptr;
                emit uploaded(source, QString(), notice != nullptr ? QString::fromUtf8(notice) : QString());
            }
        }
        if (!drawing_ || !dirty_ || module_ == nullptr || rhiTexture_ == nullptr) return;
        if (!controlsSent_) {
            library.setControls(module_, controls_.data(), static_cast<int>(controls_.size()));
            controlsSent_ = true;
        }
        dirty_ = false;
        std::array<char, 1024> error{};
        const int width = size_.width();
        const int height = size_.height();
        if (pixelsImage_.size() != size_) pixelsImage_ = QImage(size_, QImage::Format_RGBA8888);
        int result = library.drawPixels(module_, &frame_, width, height, pixelsImage_.bits(),
                                       static_cast<int>(pixelsImage_.bytesPerLine()), error.data(),
                                       static_cast<int>(error.size()));
        if (result == FTRM_DRAW_FRAMES_REPLACED) {
            result = library.drawPixels(module_, &frame_, width, height, pixelsImage_.bits(),
                                       static_cast<int>(pixelsImage_.bytesPerLine()), error.data(),
                                       static_cast<int>(error.size()));
        }
        if (result != 1) {
            emit failed(source_, ErrorText(error, tr("The map could not be drawn.")));
            return;
        }
        QRhi *const rhi = window_->rhi();
        QRhiSwapChain *const swapChain = window_->swapChain();
        QRhiCommandBuffer *const commands = swapChain != nullptr ? swapChain->currentFrameCommandBuffer() : nullptr;
        if (rhi == nullptr || commands == nullptr) return;
        QRhiResourceUpdateBatch *const batch = rhi->nextResourceUpdateBatch();
        batch->uploadTexture(rhiTexture_, pixelsImage_);
        commands->resourceUpdate(batch);
        emit drawn(source_);
    }

signals:
    // notice: the module's note about how it draws, or empty.
    void uploaded(quint64 source, const QString &error, const QString &notice);
    void drawn(quint64 source);
    void failed(quint64 source, const QString &error);

private:
    void upload(QOpenGLExtraFunctions *gl, const RenderModuleLibrary &library,
                std::array<char, 1024> *error) {
        FtrmModule *const module = incoming_;
        const quint64 source = incomingSource_;
        incoming_ = nullptr;
        if (module_ != nullptr) {
            // Its frames go with it.
            deleteSharedFrames(gl);
            library.release(module_);
            library.destroy(module_);
            module_ = nullptr;
        }
        GLint major = 0;
        GLint minor = 0;
        gl->glGetIntegerv(GL_MAJOR_VERSION, &major);
        gl->glGetIntegerv(GL_MINOR_VERSION, &minor);
        if (major < 3 || (major == 3 && minor < 3)) {
            library.destroy(module);
            emit uploaded(source,
                          tr("The In-game view needs OpenGL 3.3 or newer."), QString());
            return;
        }
        if (!library.upload(module, error->data(),
                            static_cast<int>(error->size()))) {
            library.release(module);
            library.destroy(module);
            emit uploaded(source, ErrorText(*error, tr("The map could not be loaded.")), QString());
            return;
        }
        module_ = module;
        source_ = source;
        controlsSent_ = false;
        dirty_ = true;
        const char *notice = library.deviceNotice != nullptr ? library.deviceNotice(module_) : nullptr;
        if (notice != nullptr) diagnostics::Log("render module: %s", notice);
        emit uploaded(source, QString(), notice != nullptr ? QString::fromUtf8(notice) : QString());
    }

    void draw(QOpenGLExtraFunctions *gl, const RenderModuleLibrary &library,
              std::array<char, 1024> *error) {
        const GLuint textureId =
                static_cast<GLuint>(rhiTexture_->nativeTexture().object);
        const bool shared = library.sharesFrames();
        if (!ensureFramebuffers(gl, textureId, !shared)) {
            emit failed(source_, tr("The frame could not be allocated."));
            return;
        }
        const int width = size_.width();
        const int height = size_.height();
        if (shared) {
            if (!drawShared(gl, library, error)) {
                emit failed(source_,
                            ErrorText(*error, tr("The map could not be drawn.")));
                return;
            }
        } else {
            if (!library.render(module_, &frame_, drawFramebuffer_, width,
                                height, error->data(),
                                static_cast<int>(error->size()))) {
                emit failed(source_,
                            ErrorText(*error, tr("The map could not be drawn.")));
                return;
            }
            // Into the texture top row first, as images are.
            gl->glBindFramebuffer(GL_READ_FRAMEBUFFER, drawFramebuffer_);
            gl->glBindFramebuffer(GL_DRAW_FRAMEBUFFER, textureFramebuffer_);
            gl->glDisable(GL_SCISSOR_TEST);
            gl->glBlitFramebuffer(0, 0, width, height, 0, height, width, 0,
                                  GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
        emit drawn(source_);
    }

    // A version 3 module draws on its own device into a frame it shares;
    // once OpenGL has waited for it, it is copied into the texture, top row
    // first, and handed back.
    bool drawShared(QOpenGLExtraFunctions *gl, const RenderModuleLibrary &library,
                    std::array<char, 1024> *error) {
        if (!ensureSharedFrames(gl, library, error)) {
            return false;
        }
        int index = -1;
        int drawn = library.drawShared(module_, &frame_, &index, error->data(),
                                       static_cast<int>(error->size()));
        if (drawn == FTRM_DRAW_FRAMES_REPLACED) {
            // The module's GPU device was lost and made again: its frames
            // are imported anew.
            deleteSharedFrames(gl);
            if (!ensureSharedFrames(gl, library, error)) return false;
            drawn = library.drawShared(module_, &frame_, &index, error->data(),
                                       static_cast<int>(error->size()));
        }
        if (drawn != 1) {
            return false;
        }
        if (index < 0 || index >= static_cast<int>(sharedSlots_.size())) {
            return false;
        }
        const SharedSlot &slot = sharedSlots_[static_cast<std::size_t>(index)];
        const GLenum layout = SharedFramesGl::kLayoutShaderReadOnly;
        sharedGl_.waitSemaphore(slot.ready, 0, nullptr, 1, &slot.texture, &layout);
        gl->glBindFramebuffer(GL_READ_FRAMEBUFFER, sharedFramebuffer_);
        gl->glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                   GL_TEXTURE_2D, slot.texture, 0);
        gl->glBindFramebuffer(GL_DRAW_FRAMEBUFFER, textureFramebuffer_);
        gl->glDisable(GL_SCISSOR_TEST);
        const int width = size_.width();
        const int height = size_.height();
        // The first frame tells whether OpenGL sees what the module drew.
        if (!sharedFrameChecked_) {
            sharedFrameChecked_ = true;
            if (LoadedRenderModule().drawPixels != nullptr && SharedFrameEmpty(gl, width, height)) {
                diagnostics::Log("render module: the shared frames reach OpenGL empty: "
                                 "they are copied through memory instead");
                sharedFramesEmpty.store(true);
                switchToPixels_ = true;
            }
        }
        gl->glBlitFramebuffer(0, 0, width, height, 0, height, width, 0,
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
        sharedGl_.signalSemaphore(slot.released, 0, nullptr, 1, &slot.texture, &layout);
        gl->glFlush();
        library.frameReleased(module_, index);
        return true;
    }

    // Whether the frame bound for reading is empty: every sampled pixel 0 0 0 0
    // (a drawn frame is opaque).
    static bool SharedFrameEmpty(QOpenGLExtraFunctions *gl, int width, int height) {
        const int points[][2] = {{width / 2, height / 2}, {width / 4, height / 4},
                                 {3 * width / 4, height / 4}, {width / 4, 3 * height / 4},
                                 {3 * width / 4, 3 * height / 4}};
        for (const auto &point : points) {
            unsigned char pixel[4] = {0, 0, 0, 0};
            gl->glReadPixels(point[0], point[1], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
            if (pixel[0] != 0 || pixel[1] != 0 || pixel[2] != 0 || pixel[3] != 0) return false;
        }
        return gl->glGetError() == GL_NO_ERROR;
    }

    // The module's frames at the texture's size, imported.
    bool ensureSharedFrames(QOpenGLExtraFunctions *gl,
                            const RenderModuleLibrary &library,
                            std::array<char, 1024> *error) {
        if (!sharedSlots_.empty() && sharedSize_ == size_) {
            return true;
        }
        deleteSharedFrames(gl);
        QOpenGLContext *const context = QOpenGLContext::currentContext();
        if (!sharedGlLoaded_) {
            sharedGlLoaded_ = context != nullptr && sharedGl_.load(context);
        }
        if (!sharedGlLoaded_) {
            std::snprintf(error->data(), error->size(), "%s",
                          qUtf8Printable(tr("This computer's OpenGL cannot show the In-game view.")));
            return false;
        }
        FtrmSharedFrames frames{};
        if (!library.shareFrames(module_, size_.width(), size_.height(), 2,
                                 &frames, error->data(),
                                 static_cast<int>(error->size()))) {
            return false;
        }
        sharedSlots_.resize(static_cast<std::size_t>(frames.count));
        for (int index = 0; index < frames.count; ++index) {
            SharedSlot &slot = sharedSlots_[static_cast<std::size_t>(index)];
            sharedGl_.createMemoryObjects(1, &slot.memory);
            const GLint dedicated = GL_TRUE;
            sharedGl_.memoryObjectParameteriv(slot.memory,
                                              SharedFramesGl::kDedicatedMemory, &dedicated);
            sharedGl_.importMemory(slot.memory, frames.memorySize, frames.memory[index]);
            gl->glGenTextures(1, &slot.texture);
            gl->glBindTexture(GL_TEXTURE_2D, slot.texture);
            gl->glTexParameteri(GL_TEXTURE_2D, SharedFramesGl::kTextureTiling,
                                SharedFramesGl::kOptimalTiling);
            sharedGl_.texStorageMem2D(GL_TEXTURE_2D, 1, GL_RGBA8, frames.width,
                                      frames.height, slot.memory, 0);
            sharedGl_.genSemaphores(1, &slot.ready);
            sharedGl_.genSemaphores(1, &slot.released);
            sharedGl_.importSemaphore(slot.ready, frames.ready[index]);
            sharedGl_.importSemaphore(slot.released, frames.released[index]);
        }
        gl->glBindTexture(GL_TEXTURE_2D, 0);
        gl->glGenFramebuffers(1, &sharedFramebuffer_);
        sharedSize_ = size_;
        if (gl->glGetError() != GL_NO_ERROR) {
            deleteSharedFrames(gl);
            std::snprintf(error->data(), error->size(), "%s",
                          qUtf8Printable(tr("The In-game frames could not be shared with OpenGL.")));
            return false;
        }
        return true;
    }

    void deleteSharedFrames(QOpenGLExtraFunctions *gl) {
        for (const SharedSlot &slot : sharedSlots_) {
            gl->glDeleteTextures(1, &slot.texture);
            sharedGl_.deleteMemoryObjects(1, &slot.memory);
            sharedGl_.deleteSemaphores(1, &slot.ready);
            sharedGl_.deleteSemaphores(1, &slot.released);
        }
        sharedSlots_.clear();
        if (sharedFramebuffer_ != 0u) {
            gl->glDeleteFramebuffers(1, &sharedFramebuffer_);
            sharedFramebuffer_ = 0u;
        }
        sharedSize_ = {};
    }

    void resizeTexture(const QSize &size) {
        QRhi *const rhi = window_->rhi();
        if (rhi == nullptr) {
            return;
        }
        auto *const texture =
                rhi->newTexture(QRhiTexture::RGBA8, size, 1,
                                pixels_ ? QRhiTexture::Flags() : QRhiTexture::RenderTarget);
        if (!texture->create()) {
            delete texture;
            return;
        }
        // The scene graph may still draw the old one this frame. A texture
        // made by createTextureFromRhiTexture owns its QRhiTexture and frees
        // it when texture_ is replaced below: freeing it here too was a
        // double free (heap corruption in QRhi::endFrame on resizing the
        // window, e.g. going fullscreen, with frames copied through memory).
        if (rhiTexture_ != nullptr && !textureOwnsRhiTexture_) {
            rhiTexture_->deleteLater();
        }
        rhiTexture_ = texture;
        size_ = size;
        textureOwnsRhiTexture_ = pixels_;
        texture_.reset(pixels_ ? window_->createTextureFromRhiTexture(texture)
                               : QNativeInterface::QSGOpenGLTexture::fromNative(
                                         static_cast<GLuint>(texture->nativeTexture().object), window_,
                                         size));
        texture_->setFiltering(QSGTexture::Linear);
        emit textureChanged();
    }

    // The texture's framebuffer, and with drawTarget the colour + depth
    // framebuffer a version 2 module draws into.
    bool ensureFramebuffers(QOpenGLExtraFunctions *gl, GLuint textureId,
                            bool drawTarget) {
        if (framebufferTexture_ == textureId && framebufferSize_ == size_) {
            return true;
        }
        deleteFramebuffers(gl);
        gl->glGenFramebuffers(1, &textureFramebuffer_);
        gl->glBindFramebuffer(GL_FRAMEBUFFER, textureFramebuffer_);
        gl->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                   GL_TEXTURE_2D, textureId, 0);
        const bool textureComplete =
                gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                GL_FRAMEBUFFER_COMPLETE;
        if (!drawTarget) {
            if (!textureComplete) {
                deleteFramebuffers(gl);
                return false;
            }
            framebufferTexture_ = textureId;
            framebufferSize_ = size_;
            return true;
        }

        gl->glGenRenderbuffers(1, &colorRenderbuffer_);
        gl->glBindRenderbuffer(GL_RENDERBUFFER, colorRenderbuffer_);
        gl->glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, size_.width(),
                                  size_.height());
        gl->glGenRenderbuffers(1, &depthRenderbuffer_);
        gl->glBindRenderbuffer(GL_RENDERBUFFER, depthRenderbuffer_);
        gl->glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8,
                                  size_.width(), size_.height());
        gl->glGenFramebuffers(1, &drawFramebuffer_);
        gl->glBindFramebuffer(GL_FRAMEBUFFER, drawFramebuffer_);
        gl->glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                      GL_RENDERBUFFER, colorRenderbuffer_);
        gl->glFramebufferRenderbuffer(GL_FRAMEBUFFER,
                                      GL_DEPTH_STENCIL_ATTACHMENT,
                                      GL_RENDERBUFFER, depthRenderbuffer_);
        const bool drawComplete =
                gl->glCheckFramebufferStatus(GL_FRAMEBUFFER) ==
                GL_FRAMEBUFFER_COMPLETE;
        gl->glBindRenderbuffer(GL_RENDERBUFFER, 0);
        if (!textureComplete || !drawComplete) {
            deleteFramebuffers(gl);
            return false;
        }
        framebufferTexture_ = textureId;
        framebufferSize_ = size_;
        return true;
    }

    void deleteFramebuffers(QOpenGLExtraFunctions *gl) {
        if (textureFramebuffer_ != 0u) {
            gl->glDeleteFramebuffers(1, &textureFramebuffer_);
        }
        if (drawFramebuffer_ != 0u) {
            gl->glDeleteFramebuffers(1, &drawFramebuffer_);
        }
        if (colorRenderbuffer_ != 0u) {
            gl->glDeleteRenderbuffers(1, &colorRenderbuffer_);
        }
        if (depthRenderbuffer_ != 0u) {
            gl->glDeleteRenderbuffers(1, &depthRenderbuffer_);
        }
        textureFramebuffer_ = drawFramebuffer_ = 0u;
        colorRenderbuffer_ = depthRenderbuffer_ = 0u;
        framebufferTexture_ = 0u;
        framebufferSize_ = {};
    }

    QQuickWindow *window_;
    FtrmModule *module_ = nullptr;
    quint64 source_ = 0;
    FtrmModule *incoming_ = nullptr;
    quint64 incomingSource_ = 0;

    bool drawing_ = false;
    bool dirty_ = false;
    FtrmFrame frame_{};
    std::vector<FtrmControl> controls_;
    quint64 controlsRevision_ = 0;
    bool controlsSent_ = false;

    QSize size_;
    QRhiTexture *rhiTexture_ = nullptr;
    // texture_ owns rhiTexture_ (createTextureFromRhiTexture)
    bool textureOwnsRhiTexture_ = false;
    std::unique_ptr<QSGTexture> texture_;
    GLuint textureFramebuffer_ = 0u;
    GLuint drawFramebuffer_ = 0u;
    GLuint colorRenderbuffer_ = 0u;
    GLuint depthRenderbuffer_ = 0u;
    GLuint framebufferTexture_ = 0u;
    QSize framebufferSize_;

    // A version 3 module's shared frames, imported.
    struct SharedSlot {
        GLuint memory = 0u;
        GLuint texture = 0u;
        GLuint ready = 0u;
        GLuint released = 0u;
    };
    SharedFramesGl sharedGl_;
    bool sharedGlLoaded_ = false;
    std::vector<SharedSlot> sharedSlots_;
    QSize sharedSize_;
    GLuint sharedFramebuffer_ = 0u;

    // Frames copied through memory (renderPixels).
    // Copied through memory (ftrm_draw_pixels) rather than shared; set once
    // shared frames turn out empty.
    bool pixels_;
    bool switchToPixels_ = false;
    QImage pixelsImage_;
    bool sharedFrameChecked_ = false;
};

namespace {

// Deletes the render side on the render thread.
class RendererCleanup : public QRunnable {
public:
    explicit RendererCleanup(RenderModuleRenderer *renderer)
        : renderer_(renderer) {}
    void run() override { delete renderer_; }

private:
    RenderModuleRenderer *renderer_;
};

// On the render thread: releases the renderer's module, then lets the view
// go on loading.
class ModuleRelease : public QRunnable {
public:
    ModuleRelease(RenderModuleRenderer *renderer, RenderModuleView *view)
        : renderer_(renderer), view_(view) {}
    void run() override {
        renderer_->dropModule();
        QMetaObject::invokeMethod(view_.data(), "moduleReleased", Qt::QueuedConnection);
    }

private:
    RenderModuleRenderer *renderer_;
    QPointer<RenderModuleView> view_;
};

}  // namespace

RenderModuleView::RenderModuleView(QQuickItem *parent) : QQuickItem(parent) {
    setFlag(ItemHasContents, true);
    loadingTick_.setInterval(1000);
    connect(&loadingTick_, &QTimer::timeout, this, &RenderModuleView::loadingChanged);
}

RenderModuleView::~RenderModuleView() {
    if (loader_ != nullptr) {
        loader_->wait();
        delete loader_;
    }
    if (prepared_ != nullptr) {
        LoadedRenderModule().destroy(prepared_);
    }
}

bool RenderModuleView::available() const {
    return LoadedRenderModule().loaded;
}

QString RenderModuleView::label() const { return LoadedRenderModule().label; }

bool RenderModuleView::active() const { return active_; }

void RenderModuleView::setActive(bool active) {
    if (active_ == active) {
        return;
    }
    active_ = active;
    emit activeChanged();
    startLoad();
    update();
}

QString RenderModuleView::packsDirectory() const { return packsDirectory_; }

void RenderModuleView::setPacksDirectory(const QString &directory) {
    if (packsDirectory_ == directory) {
        return;
    }
    packsDirectory_ = directory;
    ++source_;
    setReady(false);
    emit sourceChanged();
    startLoad();
}

QString RenderModuleView::mapPath() const { return mapPath_; }

void RenderModuleView::setMapPath(const QString &path) {
    if (mapPath_ == path) {
        return;
    }
    mapPath_ = path;
    ++source_;
    setReady(false);
    emit sourceChanged();
    startLoad();
}

QObject *RenderModuleView::viewer() const { return viewer_; }

void RenderModuleView::setViewer(QObject *viewer) {
    auto *const controller = qobject_cast<RaceViewerController *>(viewer);
    if (viewer_ == controller) {
        return;
    }
    if (viewer_ != nullptr) {
        disconnect(viewer_, nullptr, this, nullptr);
    }
    viewer_ = controller;
    if (controller != nullptr) {
        for (const auto signal :
             {&RaceViewerController::runsChanged,
              &RaceViewerController::selectedRunChanged,
              &RaceViewerController::timelineChanged,
              &RaceViewerController::manualInputChanged}) {
            connect(controller, signal, this,
                    &RenderModuleView::refreshControls);
        }
    }
    emit viewerChanged();
    refreshControls();
}

double RenderModuleView::raceTimeMs() const { return raceTimeMs_; }

void RenderModuleView::setRaceTimeMs(double timeMs) {
    const bool changed = raceTimeMs_ != timeMs;
    raceTimeMs_ = timeMs;
    setFrameValue(changed);
}

bool RenderModuleView::showCar() const { return showCar_; }

void RenderModuleView::setShowCar(bool show) {
    const bool changed = showCar_ != show;
    showCar_ = show;
    setFrameValue(changed);
}

QVector3D RenderModuleView::cameraPosition() const { return cameraPosition_; }

void RenderModuleView::setCameraPosition(const QVector3D &position) {
    const bool changed = cameraPosition_ != position;
    cameraPosition_ = position;
    setFrameValue(changed);
}

QVector3D RenderModuleView::cameraTarget() const { return cameraTarget_; }

void RenderModuleView::setCameraTarget(const QVector3D &target) {
    const bool changed = cameraTarget_ != target;
    cameraTarget_ = target;
    setFrameValue(changed);
}

QVector3D RenderModuleView::cameraUp() const { return cameraUp_; }

void RenderModuleView::setCameraUp(const QVector3D &up) {
    const bool changed = cameraUp_ != up;
    cameraUp_ = up;
    setFrameValue(changed);
}

float RenderModuleView::fieldOfView() const { return fieldOfView_; }

void RenderModuleView::setFieldOfView(float degrees) {
    const bool changed = fieldOfView_ != degrees;
    fieldOfView_ = degrees;
    setFrameValue(changed);
}

float RenderModuleView::clipNear() const { return clipNear_; }

void RenderModuleView::setClipNear(float distance) {
    const bool changed = clipNear_ != distance;
    clipNear_ = distance;
    setFrameValue(changed);
}

float RenderModuleView::clipFar() const { return clipFar_; }

void RenderModuleView::setClipFar(float distance) {
    const bool changed = clipFar_ != distance;
    clipFar_ = distance;
    setFrameValue(changed);
}

bool RenderModuleView::ready() const { return ready_; }

QString RenderModuleView::status() const { return status_; }

QSize RenderModuleView::frameSize() const { return frameSize_; }

QRectF RenderModuleView::framing() const { return framing_; }

void RenderModuleView::setFraming(const QRectF &framing) {
    if (framing_ == framing) {
        return;
    }
    framing_ = framing;
    emit frameChanged();
    update();
}

QSize RenderModuleView::imageSize() const {
    QSize size;
    QPointF origin;
    float fieldOfView = 0.0f;
    imageLayout(&size, &origin, &fieldOfView);
    return size;
}

QPointF RenderModuleView::imageOrigin() const {
    QSize size;
    QPointF origin;
    float fieldOfView = 0.0f;
    imageLayout(&size, &origin, &fieldOfView);
    return origin;
}

void RenderModuleView::imageLayout(QSize *size, QPointF *origin,
                                   float *fieldOfView) const {
    const QSize view = pixelSize();
    const qreal ratio = window() != nullptr ? window()->devicePixelRatio() : 1.0;
    const QRectF framed = framing_.isEmpty()
            ? QRectF(QPointF(0, 0), QSizeF(view))
            : QRectF(framing_.x() * ratio, framing_.y() * ratio,
                     framing_.width() * ratio, framing_.height() * ratio);
    const QPointF center = framed.center();
    // Symmetric around the framed part's centre, reaching every edge.
    const auto even = [](double value) {
        return std::max(2, static_cast<int>(std::ceil(value / 2.0)) * 2);
    };
    const int width = even(2.0 * std::max(center.x(), view.width() - center.x()));
    const int height = even(2.0 * std::max(center.y(), view.height() - center.y()));
    *size = QSize(width, height);
    *origin = QPointF(width / 2.0 - center.x(), height / 2.0 - center.y());
    const double halfAngle = qDegreesToRadians(static_cast<double>(fieldOfView_)) / 2.0;
    *fieldOfView = static_cast<float>(qRadiansToDegrees(
            2.0 * std::atan(std::tan(halfAngle) * height /
                            std::max(1.0, framed.height()))));
}

bool RenderModuleView::isTextureProvider() const { return true; }

QSGTextureProvider *RenderModuleView::textureProvider() const {
    // Called on the render thread, like updatePaintNode.
    ensureRenderer();
    return renderer_;
}

void RenderModuleView::ensureRenderer() const {
    if (renderer_ != nullptr || window() == nullptr) {
        return;
    }
    auto *const self = const_cast<RenderModuleView *>(this);
    renderer_ = new RenderModuleRenderer(window());
    connect(window(), &QQuickWindow::beforeRendering, renderer_,
            &RenderModuleRenderer::render, Qt::DirectConnection);
    connect(window(), &QQuickWindow::sceneGraphInvalidated, self,
            &RenderModuleView::cleanup, Qt::DirectConnection);
    connect(renderer_, &RenderModuleRenderer::uploaded, self,
            &RenderModuleView::uploadFinished, Qt::QueuedConnection);
    connect(renderer_, &RenderModuleRenderer::drawn, self,
            &RenderModuleView::frameDrawn, Qt::QueuedConnection);
    connect(renderer_, &RenderModuleRenderer::failed, self,
            &RenderModuleView::frameFailed, Qt::QueuedConnection);
}

QSGNode *RenderModuleView::updatePaintNode(QSGNode *node,
                                           UpdatePaintNodeData *) {
    // The GUI thread waits meanwhile: everything the frame needs is copied
    // here, so the module's frame and the 3D view's show the same moment.
    if (window() == nullptr || !available()) {
        delete node;
        return nullptr;
    }
    ensureRenderer();
    if (prepared_ != nullptr) {
        renderer_->takeModule(prepared_, preparedSource_);
        prepared_ = nullptr;
    }
    FtrmFrame frame{};
    const QVector3D *vectors[] = {&cameraPosition_, &cameraTarget_,
                                  &cameraUp_};
    float *fields[] = {frame.camera.position, frame.camera.target,
                       frame.camera.up};
    for (int i = 0; i < 3; ++i) {
        fields[i][0] = vectors[i]->x();
        fields[i][1] = vectors[i]->y();
        fields[i][2] = vectors[i]->z();
    }
    QSize imageSize;
    QPointF imageOrigin;
    float imageFieldOfView = fieldOfView_;
    imageLayout(&imageSize, &imageOrigin, &imageFieldOfView);
    frame.camera.verticalFovDegrees = imageFieldOfView;
    frame.camera.nearClip = clipNear_;
    frame.camera.farClip = clipFar_;
    frame.raceTimeMs = raceTimeMs_;
    frame.showCar = showCar_ ? 1 : 0;
    const bool drawing = active_ && loadingSource_ != 0 &&
                         width() > 0 && height() > 0;
    renderer_->setFrame(drawing, frame, imageSize, controls_,
                        controlsRevision_);

    QSGTexture *const texture = renderer_->texture();
    if (texture == nullptr || !ready_) {
        delete node;
        return nullptr;
    }
    auto *textureNode = static_cast<QSGSimpleTextureNode *>(node);
    if (textureNode == nullptr) {
        textureNode = new QSGSimpleTextureNode;
        textureNode->setFiltering(QSGTexture::Linear);
    }
    textureNode->setTexture(texture);
    textureNode->setRect(boundingRect());
    // The module's image reaches past the view.
    textureNode->setSourceRect(QRectF(imageOrigin, QSizeF(pixelSize())));
    return textureNode;
}

void RenderModuleView::geometryChange(const QRectF &newGeometry,
                                      const QRectF &oldGeometry) {
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size()) {
        const QSize size = pixelSize();
        if (frameSize_ != size) {
            frameSize_ = size;
            emit readyChanged();
        }
        emit frameChanged();
        update();
    }
}

void RenderModuleView::releaseResources() {
    // The window's scene graph is going: the module's OpenGL objects go
    // with it, on the render thread.
    if (renderer_ != nullptr && window() != nullptr) {
        window()->scheduleRenderJob(new RendererCleanup(renderer_),
                                    QQuickWindow::BeforeSynchronizingStage);
        renderer_ = nullptr;
    }
    reloadLater();
}

void RenderModuleView::cleanup() {
    // Render thread, scene graph invalidated: the context is still current.
    delete renderer_;
    renderer_ = nullptr;
    QMetaObject::invokeMethod(this, &RenderModuleView::reloadLater,
                              Qt::QueuedConnection);
}

void RenderModuleView::reloadLater() {
    // A new scene graph needs the map uploaded again.
    if (prepared_ == nullptr) {
        loadingSource_ = 0;
    }
    setReady(false);
    QMetaObject::invokeMethod(this, &RenderModuleView::startLoad,
                              Qt::QueuedConnection);
}

QSize RenderModuleView::pixelSize() const {
    const qreal ratio = window() != nullptr ? window()->devicePixelRatio() : 1.0;
    return QSize(std::max(1, static_cast<int>(std::lround(width() * ratio))),
                 std::max(1, static_cast<int>(std::lround(height() * ratio))));
}

void RenderModuleView::startLoad() {
    if (!available() || !active_ || packsDirectory_.isEmpty() ||
        mapPath_.isEmpty() || loadingSource_ == source_ ||
        loader_ != nullptr) {
        return;
    }
    if (window() != nullptr && window()->rendererInterface() != nullptr &&
        window()->rendererInterface()->graphicsApi() !=
                QSGRendererInterface::OpenGL && !RenderModuleCopiesFrames(window())) {
        setStatus(tr("The In-game view needs OpenGL 3.3, which this "
                     "computer's graphics driver does not offer."));
        return;
    }
    // The module shown goes first (RenderModuleRenderer::dropModule).
    if (renderer_ != nullptr && window() != nullptr && window()->isExposed() &&
        !moduleReleased_) {
        if (!releasing_) {
            releasing_ = true;
            setReady(false);
            window()->scheduleRenderJob(
                    new ModuleRelease(renderer_, this),
                    QQuickWindow::BeforeSynchronizingStage);
            window()->update();
        }
        return;
    }
    moduleReleased_ = false;
    const quint64 source = source_;
    loadingSource_ = source;
    setReady(false);
    setLoading(true);
    setStatus(tr("Loading the map…"));
    const QByteArray packs = packsDirectory_.toUtf8();
    const QByteArray map = mapPath_.toUtf8();
    const QByteArray cache = RenderModuleCacheDirectory().toUtf8();
    auto context = std::make_shared<RenderModuleWorkerContext>();
    // The slow part of a load; the render thread uploads the result.
    loader_ = QThread::create([this, packs, map, cache, source, context] {
        const RenderModuleLibrary &library = LoadedRenderModule();
        std::array<char, 1024> error{};
        // A module that shares frames draws on a device of its own: the
        // one the window's OpenGL runs on.
        const bool ownContext = !library.sharesFrames() && context->makeCurrent();
        FtrmModule *module =
                library.create(packs.constData(), cache.constData(),
                               error.data(), static_cast<int>(error.size()));
        const RenderModuleOpenGlDevice &device = RenderModuleOpenGlDeviceIds();
        if (module != nullptr && library.selectDevice != nullptr && device.valid &&
            !library.selectDevice(module, device.device, device.driver)) {
            diagnostics::Log("render module: no Vulkan device matches OpenGL's");
        }
        if (module != nullptr &&
            !library.prepare(module, map.constData(), ownContext ? 1 : 0,
                             error.data(), static_cast<int>(error.size()))) {
            library.destroy(module);
            module = nullptr;
        }
        context->release();
        const QString message = module != nullptr
                ? QString()
                : ErrorText(error, tr("The map could not be loaded."));
        QMetaObject::invokeMethod(
                this,
                [this, module, message, source, context] {
                    // The context's surface goes on this thread.
                    loadPrepared(module, message, source);
                },
                Qt::QueuedConnection);
    });
    loader_->setObjectName(QStringLiteral("RenderModuleLoad"));
    loader_->start();
}

void RenderModuleView::moduleReleased() {
    releasing_ = false;
    moduleReleased_ = true;
    startLoad();
}

void RenderModuleView::loadPrepared(FtrmModule *module, const QString &error,
                                    quint64 source) {
    loader_->wait();
    delete loader_;
    loader_ = nullptr;
    if (source != source_) {
        if (module != nullptr) {
            LoadedRenderModule().destroy(module);
        }
        loadingSource_ = 0;
        startLoad();
        return;
    }
    if (module == nullptr) {
        // Tried again only when the packs or the map change.
        setLoading(false);
        setStatus(error);
        return;
    }
    if (prepared_ != nullptr) {
        LoadedRenderModule().destroy(prepared_);
    }
    prepared_ = module;
    preparedSource_ = source;
    setStatus(tr("Sending the map to the graphics card…"));
    update();
}

void RenderModuleView::uploadFinished(quint64 source, const QString &error,
                                      const QString &notice) {
    if (source != source_) {
        return;
    }
    notice_ = notice;
    if (!error.isEmpty()) {
        setReady(false);
        setLoading(false);
        setStatus(error);
        return;
    }
    setStatus(tr("Drawing the first frame…"));
    update();
}

void RenderModuleView::frameDrawn(quint64 source) {
    if (source != source_ || ready_) {
        return;
    }
    frameSize_ = pixelSize();
    // (The module's note on how it draws stays shown.)
    setStatus(notice_);
    setLoading(false);
    setReady(true);
    // The map is in: what preparing it and the previous map used goes back.
    QTimer::singleShot(0, this, [] { ReturnFreedMemory(); });
}

void RenderModuleView::frameFailed(quint64 source, const QString &error) {
    if (source != source_) {
        return;
    }
    setReady(false);
    setLoading(false);
    setStatus(error);
}

void RenderModuleView::refreshControls() {
    std::vector<FtrmControl> controls =
            viewer_ != nullptr ? RenderModuleControls(viewer_->selectedRunInputs())
                               : std::vector<FtrmControl>{};
    const bool same = controls.size() == controls_.size() &&
            std::equal(controls.begin(), controls.end(), controls_.begin(),
                       [](const FtrmControl &a, const FtrmControl &b) {
                           return a.timeMs == b.timeMs &&
                                  a.control == b.control &&
                                  a.value == b.value;
                       });
    if (same) {
        return;
    }
    controls_ = std::move(controls);
    ++controlsRevision_;
    emit frameChanged();
    update();
}

void RenderModuleView::setFrameValue(bool changed) {
    if (!changed) {
        return;
    }
    emit frameChanged();
    if (active_) {
        update();
    }
}

void RenderModuleView::setStatus(const QString &status) {
    if (status_ != status) {
        if (loading_) {
            diagnostics::Log("in-game view: %s (%lld ms into the load)",
                             status.isEmpty() ? "ready" : qUtf8Printable(status),
                             static_cast<long long>(loadingClock_.elapsed()));
        } else {
            diagnostics::Log("in-game view: %s", status.isEmpty() ? "ready" : qUtf8Printable(status));
        }
        status_ = status;
        emit statusChanged();
    }
}

bool RenderModuleView::loading() const { return loading_; }

int RenderModuleView::loadingSeconds() const {
    return loading_ ? static_cast<int>(loadingClock_.elapsed() / 1000) : 0;
}

void RenderModuleView::setLoading(bool loading) {
    if (loading_ == loading) {
        return;
    }
    loading_ = loading;
    if (loading) {
        loadingClock_.start();
        loadingTick_.start();
    } else {
        loadingTick_.stop();
    }
    emit loadingChanged();
}

void RenderModuleView::setReady(bool ready) {
    if (ready_ != ready) {
        ready_ = ready;
        emit readyChanged();
        update();
    }
}

}  // namespace forevertas::viewer

#include "render_module_view.moc"
