#ifndef FOREVERTAS_TESTS_THREAD_LATCH_H
#define FOREVERTAS_TESTS_THREAD_LATCH_H

// Holds background work where it begins (app/background_threads.h,
// BackgroundThreadPoint) until the test lets it go: what must happen while it
// runs happens then, on any machine. Work held longer than giveUpMs goes on
// by itself, so a window thread waiting for it fails the test, not hangs it.
#include "app/background_threads.h"

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace forevertas::tests {

class ThreadLatch {
public:
    explicit ThreadLatch(std::vector<std::string> held, int giveUpMs = 10000) : state_(std::make_shared<State>()) {
        app::SetBackgroundThreadPointForTesting([state = state_, held = std::move(held), giveUpMs](const char *what) {
            std::unique_lock<std::mutex> lock(state->lock);
            state->reached.emplace_back(what);
            for (const std::string &name : held) {
                if (name != what) continue;
                if (!state->change.wait_for(lock, std::chrono::milliseconds(giveUpMs), [&] { return state->released; }))
                    state->gaveUp = true;
                return;
            }
        });
    }
    ~ThreadLatch() {
        release();
        app::SetBackgroundThreadPointForTesting({});
    }
    ThreadLatch(const ThreadLatch &) = delete;
    ThreadLatch &operator=(const ThreadLatch &) = delete;

    bool reached(const std::string &what) const {
        const std::lock_guard<std::mutex> lock(state_->lock);
        for (const std::string &name : state_->reached)
            if (name == what) return true;
        return false;
    }
    // Something held went on before release(): the test's own thread had waited for it.
    bool gaveUp() const {
        const std::lock_guard<std::mutex> lock(state_->lock);
        return state_->gaveUp;
    }
    void release() {
        const std::lock_guard<std::mutex> lock(state_->lock);
        state_->released = true;
        state_->change.notify_all();
    }

private:
    struct State {
        mutable std::mutex lock;
        std::condition_variable change;
        std::vector<std::string> reached;
        bool released = false;
        bool gaveUp = false;
    };
    std::shared_ptr<State> state_;
};

}  // namespace forevertas::tests

#endif
