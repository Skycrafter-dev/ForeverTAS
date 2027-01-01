#include "app/cycle_saves.h"

#include "diagnostics/diagnostics_log.h"

#include <algorithm>
#include <exception>
#include <thread>
#include <utility>

namespace forevertas::app {

CycleSaves::CycleSaves(Write write, Saved saved, std::vector<std::chrono::milliseconds> pauses)
    : write_(std::move(write)), saved_(std::move(saved)), pauses_(std::move(pauses)) {}

void CycleSaves::add(PreparedCycle cycle) {
    waiting_.push_back(std::move(cycle));
    if (waiting_.size() <= kMaximumWaiting) return;
    const auto worst = std::min_element(waiting_.begin(), waiting_.end(), [](const PreparedCycle &a, const PreparedCycle &b) {
        return a.score < b.score;
    });
    diagnostics::Log("search: restart %llu's result is dropped: too many wait to be saved",
                     static_cast<unsigned long long>(worst->restart));
    waiting_.erase(worst);
    ++dropped_;
}

bool CycleSaves::saveOnce() {
    while (!waiting_.empty()) {
        const PreparedCycle &next = waiting_.front();
        try {
            write_(next);
        } catch (const CycleExists &error) {
            // (never overwritten; the others need not wait for it)
            diagnostics::Log("search: restart %llu: %s", static_cast<unsigned long long>(next.restart), error.what());
            waiting_.pop_front();
            continue;
        } catch (const std::exception &error) {
            const QString problem = QString::fromUtf8(error.what());
            if (problem != problem_)
                diagnostics::Log("search: restart %llu's result waits to be saved: %s",
                                 static_cast<unsigned long long>(next.restart), error.what());
            problem_ = problem;
            return false;
        }
        const std::uint64_t restart = next.restart;
        waiting_.pop_front();
        saved_(restart);
    }
    problem_.clear();
    return true;
}

bool CycleSaves::save(bool patient) {
    if (saveOnce()) return true;
    if (!patient) return false;
    for (const std::chrono::milliseconds pause : pauses_) {
        std::this_thread::sleep_for(pause);
        if (saveOnce()) return true;
    }
    return false;
}

}  // namespace forevertas::app
