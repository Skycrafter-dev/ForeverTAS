#include "searches/search_thread.h"

#include "searches/search_runner.h"

#include <exception>
#include <memory>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace forevertas {
namespace {

using Body = std::function<void()>;

// The body is the thread's own, and what it holds goes when it ends: a search
// may hold the very object its SearchThread is in.
void RunBody(void *raw) {
    const std::unique_ptr<Body> body(static_cast<Body *>(raw));
    (*body)();
}

#if defined(_WIN32)
DWORD WINAPI Entry(void *body) {
    RunBody(body);
    return 0;
}
#else
void *Entry(void *body) {
    RunBody(body);
    return nullptr;
}
#endif

}  // namespace

SearchThread::SearchThread(Body body) {
    auto own = std::make_unique<Body>(std::move(body));
#if defined(_WIN32)
    handle_ = CreateThread(nullptr, kSearchThreadStackBytes, &Entry, own.get(),
                           STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (handle_ == nullptr) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                "starting a search thread");
    }
#else
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, kSearchThreadStackBytes);
    const int error = pthread_create(&thread_, &attributes, &Entry, own.get());
    pthread_attr_destroy(&attributes);
    if (error != 0) {
        throw std::system_error(error, std::generic_category(), "starting a search thread");
    }
    started_ = true;
#endif
    static_cast<void>(own.release());
}

SearchThread::SearchThread(SearchThread &&other) noexcept
#if defined(_WIN32)
    : handle_(std::exchange(other.handle_, nullptr)) {
}
#else
    : thread_(other.thread_),
      started_(std::exchange(other.started_, false)) {
}
#endif

SearchThread &SearchThread::operator=(SearchThread &&other) noexcept {
    if (this == &other) return *this;
    if (joinable()) std::terminate();
#if defined(_WIN32)
    handle_ = std::exchange(other.handle_, nullptr);
#else
    thread_ = other.thread_;
    started_ = std::exchange(other.started_, false);
#endif
    return *this;
}

SearchThread::~SearchThread() {
    if (joinable()) join();
}

bool SearchThread::joinable() const {
#if defined(_WIN32)
    return handle_ != nullptr;
#else
    return started_;
#endif
}

void SearchThread::join() {
#if defined(_WIN32)
    WaitForSingleObject(handle_, INFINITE);
    CloseHandle(handle_);
    handle_ = nullptr;
#else
    pthread_join(thread_, nullptr);
    started_ = false;
#endif
}

}  // namespace forevertas
