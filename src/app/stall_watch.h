#ifndef FOREVERTAS_APP_STALL_WATCH_H
#define FOREVERTAS_APP_STALL_WATCH_H

#include <chrono>
#include <optional>
#include <string>

namespace forevertas::app {

// Whether the whole app was stopped (the computer suspended, a virtual machine
// held back) between two rounds of the watch's loop, which come every few
// milliseconds: over a second without one. Its own long work in a round
// (every thread's stack, a report) is not such a stop: workDone after it.
class WholeAppStop {
public:
    using Clock = std::chrono::steady_clock;
    explicit WholeAppStop(Clock::time_point now) : last_(now) {}
    // A round begins: how long the app was stopped before it, if it was.
    std::optional<Clock::duration> roundBegins(Clock::time_point now) {
        const Clock::duration gap = now - last_;
        last_ = now;
        return gap > std::chrono::seconds(1) ? std::optional<Clock::duration>(gap) : std::nullopt;
    }
    void workDone(Clock::time_point now) { last_ = now; }

private:
    Clock::time_point last_;
};

// The UI freeze watch: a thread pings the calling (GUI) thread every 25 ms;
// while it does not answer for more than 40 ms, the watch samples where it
// is (its stack, every 10 ms; at most 150 samples, spread over a longer
// freeze). A freeze over 100 ms goes to the log with its length and the
// functions it spent its time in, so a "it lags when..." report comes with
// its cause. Costs a queued call every 25 ms otherwise. Started before the
// window loads, it also covers the start up to the first events.
void StartStallWatch();
void StopStallWatch();
// Every thread's stack (a few samples each) to the log, with the reason: where
// a stuck search waits. Sampled on the watch's thread; nothing without it.
void LogThreadStacks(const std::string &reason);

}  // namespace forevertas::app

#endif
