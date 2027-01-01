// A search's thread (searches/search_thread.h): the stack a search needs on
// every system, and nothing its body holds left behind.
#include "searches/search_runner.h"
#include "searches/search_thread.h"

#include <atomic>
#include <cstddef>
#include <iostream>
#include <memory>
#include <utility>

using forevertas::SearchThread;

namespace {

bool Check(bool okay, const char *what) {
    if (!okay) std::cerr << "FAILED: " << what << '\n';
    return okay;
}

// Uses `bytes` of stack, a page or more at a time.
int UseStack(std::size_t bytes) {
    volatile char frame[16384];
    for (std::size_t at = 0; at < sizeof frame; at += 1024) frame[at] = static_cast<char>(at);
    if (bytes <= sizeof frame) return frame[0];
    return UseStack(bytes - sizeof frame) + frame[1024];
}

// As a lent search is kept: with its own thread, whose body holds it.
struct Job {
    SearchThread thread;
    std::atomic<bool> ran{false};
};

}  // namespace

int main() {
    bool okay = true;
    // more than any system's own thread stack, half of a search's
    std::atomic<int> used{-1};
    {
        SearchThread thread([&used] { used = UseStack(forevertas::kSearchThreadStackBytes / 2u); });
        okay &= Check(thread.joinable(), "a started thread is not joinable");
        thread.join();
        okay &= Check(!thread.joinable(), "a joined thread is still joinable");
    }
    okay &= Check(used >= 0, "the thread did not run");

    std::weak_ptr<Job> watched;
    {
        auto job = std::make_shared<Job>();
        watched = job;
        job->thread = SearchThread([job] { job->ran = true; });
        job->thread.join();
        okay &= Check(job->ran, "a thread moved into place did not run");
    }
    okay &= Check(watched.expired(), "a finished thread keeps what its body held");

    std::atomic<bool> ran{false};
    {
        SearchThread first([&ran] { ran = true; });
        SearchThread second(std::move(first));
        okay &= Check(!first.joinable() && second.joinable(), "a moved thread is not the new one's");
    }   // (waits)
    okay &= Check(ran, "destroying a running thread did not wait for it");
    std::cout << (okay ? "search thread tests passed\n" : "search thread tests FAILED\n");
    return okay ? 0 : 1;
}
