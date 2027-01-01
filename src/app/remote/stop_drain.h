#ifndef FOREVERTAS_APP_REMOTE_STOP_DRAIN_H
#define FOREVERTAS_APP_REMOTE_STOP_DRAIN_H

#include <chrono>
#include <optional>

namespace forevertas::app::remote {

inline constexpr auto kRemoteStopGrace = std::chrono::seconds(3);

// A busy device gets a short chance to settle, not control of the local
// search's lifetime. Escalating from Stop to Cancel never extends the wait.
class RemoteStopDrain {
public:
    using Clock = std::chrono::steady_clock;
    enum class Action { None, SendStop, SendCancel, StopExpired, CancelExpired };

    Action Poll(Clock::time_point now, bool stop, bool cancel) {
        if (cancel && !cancelling_) {
            cancelling_ = true;
            if (!started_) started_ = now;
            return Action::SendCancel;
        }
        if (stop && !started_) {
            started_ = now;
            return Action::SendStop;
        }
        if (started_ && now - *started_ >= kRemoteStopGrace)
            return cancelling_ ? Action::CancelExpired : Action::StopExpired;
        return Action::None;
    }

    bool stopping() const { return started_.has_value(); }
    bool cancelling() const { return cancelling_; }

private:
    std::optional<Clock::time_point> started_;
    bool cancelling_ = false;
};

}  // namespace forevertas::app::remote

#endif
