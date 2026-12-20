#pragma once

#include "searches/search_algorithm.h"

#include <mutex>
#include <optional>
#include <utility>

namespace forevertas::app {

// GPU winners have their timelines sampled asynchronously. Counters start over on
// every restart, so a stopped winner can adopt frames only from its own generation.
struct SearchBaseGeneration {
    std::uint64_t restart;
    int baseRevision;
    bool operator==(const SearchBaseGeneration &other) const {
        return restart == other.restart && baseRevision == other.baseRevision;
    }
};

class RestartTimelineSample final {
public:
    void begin(SearchBaseGeneration id) {
        const std::lock_guard lock(mutex_);
        active_ = id;
        sampled_.reset();
    }
    bool remember(SearchBaseGeneration id, const SearchLiveUpdate &live) {
        const std::lock_guard lock(mutex_);
        if (!active_ || !(*active_ == id) || live.bestTimeline.empty()) return false;
        sampled_ = Sample{live.winnerSource, live.winningIterationIndex,
                          live.mutationImprovementCount, live.bestTimeline};
        return true;
    }
    bool restore(SearchBaseGeneration id, SearchLiveUpdate &live) {
        const std::lock_guard lock(mutex_);
        if (!active_ || !(*active_ == id) || !live.bestTimeline.empty() || !sampled_ ||
            sampled_->winnerSource != live.winnerSource ||
            sampled_->winningIterationIndex != live.winningIterationIndex ||
            sampled_->mutationImprovementCount != live.mutationImprovementCount) return false;
        live.bestTimeline = std::move(sampled_->bestTimeline);
        sampled_.reset();
        return true;
    }
private:
    struct Sample {
        SearchWinnerSource winnerSource;
        std::optional<std::uint64_t> winningIterationIndex;
        std::uint64_t mutationImprovementCount;
        std::vector<SearchTimelineFrame> bestTimeline;
    };
    std::mutex mutex_;
    std::optional<SearchBaseGeneration> active_;
    std::optional<Sample> sampled_;
};

} // namespace forevertas::app
