// (std::tmpfile: MSVC's CRT calls it unsafe; a test's temporary file is what it is for)
#if defined(_WIN32) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "app/stall_watch.h"
#include "diagnostics/diagnostics_log.h"

#include <chrono>
#include <cstdio>
#include <iostream>
#include <string>

namespace {

bool Check(bool condition, const char *message) {
    if (!condition) std::cerr << "FAIL: " << message << '\n';
    return condition;
}

// The watch's own long work (every thread's stack during a freeze) is not the
// whole app stopped; a gap between its rounds is.
bool TestWholeAppStop() {
    using namespace std::chrono_literals;
    using forevertas::app::WholeAppStop;
    WholeAppStop::Clock::time_point now{};
    WholeAppStop stop(now);
    bool okay = Check(!stop.roundBegins(now += 2ms), "an ordinary round was taken for a stop");
    now += 1500ms;   // the stacks logged
    stop.workDone(now);
    okay &= Check(!stop.roundBegins(now += 2ms), "the watch's own logging was taken for a stopped app");
    const auto gap = stop.roundBegins(now += 5s);
    okay &= Check(gap && *gap == 5s, "a suspended app was not noticed");
    okay &= Check(!stop.roundBegins(now += 2ms), "one stop was told twice");
    stop.workDone(now += 3s);
    okay &= Check(stop.roundBegins(now += 2s).has_value(), "a stop right after the watch's own work was not noticed");
    return okay;
}

// Every thread's stack is one message of tens of kilobytes: the last thread's is in the log too.
bool TestLongMessage() {
    std::FILE *log = std::tmpfile();
    if (!Check(log != nullptr, "no temporary file")) return false;
    forevertas::diagnostics::UseLogFile(log);
    const std::string stacks(60000, 'x');
    forevertas::diagnostics::Log("stacks:%s render thread", stacks.c_str());
    forevertas::diagnostics::Log("next");
    forevertas::diagnostics::UseLogFile(nullptr);
    std::string written;
    std::rewind(log);
    char part[4096];
    for (std::size_t got = 0; (got = std::fread(part, 1, sizeof part, log)) > 0;) written.append(part, got);
    std::fclose(log);
    const bool whole = Check(written.find("stacks:" + stacks + " render thread\n") != std::string::npos,
                             "a long message was cut");
    const bool next = Check(written.find("] next\n") != std::string::npos, "the message after a long one is missing");
    return whole && next;
}

}  // namespace

int main() {
    const bool stop = TestWholeAppStop();
    const bool longMessage = TestLongMessage();
    const bool okay = stop && longMessage;
    std::cout << (okay ? "PASS" : "FAIL") << '\n';
    return okay ? 0 : 1;
}
