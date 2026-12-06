#ifndef FOREVERTAS_APP_STALL_WATCH_H
#define FOREVERTAS_APP_STALL_WATCH_H

#include <string>

namespace forevertas::app {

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
