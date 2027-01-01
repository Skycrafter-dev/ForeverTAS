#include "app/remote/stop_drain.h"

#include <chrono>
#include <cstdio>
#include <stdexcept>

namespace {
using forevertas::app::remote::RemoteStopDrain;
using namespace std::chrono_literals;
using Action = RemoteStopDrain::Action;

void Check(bool ok, const char *why) {
    if (!ok) throw std::runtime_error(why);
}
}  // namespace

int main() {
    try {
        const auto start = RemoteStopDrain::Clock::time_point{} + 15s;
        RemoteStopDrain stop;
        Check(stop.Poll(start, false, false) == Action::None &&
              stop.Poll(start + 10min, false, false) == Action::None && !stop.stopping(),
              "a running search must not have a stop deadline");
        Check(stop.Poll(start + 10min, true, false) == Action::SendStop && stop.stopping(),
              "send one graceful stop request");
        Check(stop.Poll(start + 10min + 2999ms, true, false) == Action::None &&
              !stop.cancelling(), "do not re-send or cut the normal grace short");
        Check(stop.Poll(start + 10min + 3s, true, false) == Action::StopExpired,
              "an unfinished graceful stop must settle");
        RemoteStopDrain cancel;
        Check(cancel.Poll(start, true, true) == Action::SendCancel && cancel.cancelling(),
              "user stop that also cancels must send cancel only");
        Check(cancel.Poll(start + 2999ms, true, true) == Action::None,
              "cancel is sent once");
        Check(cancel.Poll(start + 3s, false, false) == Action::CancelExpired,
              "cancel remains latched even if the request flags change");
        RemoteStopDrain upgrade;
        Check(upgrade.Poll(start, true, false) == Action::SendStop &&
              upgrade.Poll(start + 2900ms, true, true) == Action::SendCancel &&
              upgrade.Poll(start + 2999ms, true, true) == Action::None &&
              upgrade.Poll(start + 3s, true, true) == Action::CancelExpired,
              "escalating a stop must not extend its original deadline");
        std::puts("Remote stop drain: normal, graceful, cancel and escalation passed");
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
