#ifndef FOREVERTAS_SEARCHES_SEARCH_THREAD_H
#define FOREVERTAS_SEARCHES_SEARCH_THREAD_H

#include <functional>

#if !defined(_WIN32)
#include <pthread.h>
#endif

namespace forevertas {

// A thread with a search thread's stack (kSearchThreadStackBytes), for
// everything that runs a search: Windows gives a std::thread 1 MB, too little
// for a GPU search's set-up. Used as a std::thread, but destroying one still
// running waits for it.
class SearchThread {
public:
    SearchThread() = default;
    // Throws std::system_error when the thread cannot start.
    explicit SearchThread(std::function<void()> body);
    SearchThread(SearchThread &&other) noexcept;
    // (this one must have been joined, or never started)
    SearchThread &operator=(SearchThread &&other) noexcept;
    SearchThread(const SearchThread &) = delete;
    SearchThread &operator=(const SearchThread &) = delete;
    ~SearchThread();

    bool joinable() const;
    void join();

private:
#if defined(_WIN32)
    void *handle_ = nullptr;
#else
    pthread_t thread_{};
    bool started_ = false;
#endif
};

}  // namespace forevertas

#endif
