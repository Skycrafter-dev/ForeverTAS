#ifndef FOREVERTAS_VIEWER_SHARED_FRAMES_GL_H
#define FOREVERTAS_VIEWER_SHARED_FRAMES_GL_H

#include <QOpenGLContext>
#include <QOpenGLFunctions>

#include <cstdint>
#include <type_traits>

#include "viewer/render_module_api.h"

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace forevertas::viewer {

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
    static constexpr GLenum kHandleOpaqueWin32Kmt = 0x9588;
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

    // Imports a handle of the module's (FtrmSharedFrames, of handleType),
    // which then belongs to OpenGL (an fd), is closed (an NT handle) or is
    // left as it is (a global KMT handle).
    void importMemory(GLuint memory, quint64 size, long long handle, int handleType = 0) const {
#if defined(Q_OS_WIN)
        void *const nt = reinterpret_cast<void *>(static_cast<std::intptr_t>(handle));
        const bool kmt = handleType == FTRM_HANDLE_OPAQUE_WIN32_KMT;
        importMemoryWin32Handle(memory, size, kmt ? kHandleOpaqueWin32Kmt : kHandleOpaqueWin32, nt);
        if (!kmt) CloseHandle(nt);
#else
        static_cast<void>(handleType);
        importMemoryFd(memory, size, kHandleOpaqueFd, static_cast<GLint>(handle));
#endif
    }
    void importSemaphore(GLuint semaphore, long long handle, int handleType = 0) const {
#if defined(Q_OS_WIN)
        void *const nt = reinterpret_cast<void *>(static_cast<std::intptr_t>(handle));
        const bool kmt = handleType == FTRM_HANDLE_OPAQUE_WIN32_KMT;
        importSemaphoreWin32Handle(semaphore, kmt ? kHandleOpaqueWin32Kmt : kHandleOpaqueWin32, nt);
        if (!kmt) CloseHandle(nt);
#else
        static_cast<void>(handleType);
        importSemaphoreFd(semaphore, kHandleOpaqueFd, static_cast<GLint>(handle));
#endif
    }
};


}  // namespace forevertas::viewer

#endif
