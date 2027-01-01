#ifndef FOREVERTAS_APP_CYCLE_SAVES_H
#define FOREVERTAS_APP_CYCLE_SAVES_H

#include "app/search_session_store.h"

#include <QString>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

namespace forevertas::app {

// The results of a search's restarts on their way to its History session. One
// that cannot be saved (a full disk, a file held by an antivirus, a drive that
// went away) waits here, and is tried again with the next one: the search
// goes on.
class CycleSaves final {
public:
    using Write = std::function<void(const PreparedCycle &)>;   // throws when it cannot
    using Saved = std::function<void(std::uint64_t restart)>;

    // The most that wait: beyond it the worst score goes.
    static constexpr std::size_t kMaximumWaiting = 1000;

    CycleSaves(Write write, Saved saved,
               std::vector<std::chrono::milliseconds> pauses = {std::chrono::milliseconds(100),
                                                                std::chrono::milliseconds(300),
                                                                std::chrono::milliseconds(600)});

    void add(PreparedCycle cycle);
    // Saves what waits, oldest first. patient: tries again after short
    // pauses before it gives up. False when some still wait.
    bool save(bool patient);
    std::size_t waiting() const { return waiting_.size(); }
    // Results given up for room.
    std::size_t dropped() const { return dropped_; }
    // Why the last save failed.
    const QString &problem() const { return problem_; }

private:
    bool saveOnce();

    Write write_;
    Saved saved_;
    std::vector<std::chrono::milliseconds> pauses_;
    std::deque<PreparedCycle> waiting_;
    std::size_t dropped_ = 0;
    QString problem_;
};

}  // namespace forevertas::app

#endif
