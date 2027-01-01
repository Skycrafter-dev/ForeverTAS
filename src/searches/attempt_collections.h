#ifndef FOREVERTAS_ATTEMPT_COLLECTIONS_H
#define FOREVERTAS_ATTEMPT_COLLECTIONS_H

#include "searches/search_algorithm.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace forevertas {

// "Build on each new best" with collectAttempts N (not 0): the attempts kN to kN + N - 1 are collection k. All of them
// start from one base, and the best run found by then is the base of the next collection. Collections go by the
// attempt's number, so every engine changes its base at the same attempt.
struct AttemptCollections {
    std::uint64_t attempts = 0u;

    bool On() const noexcept { return attempts != 0u; }
    std::uint64_t Of(std::uint64_t attempt) const noexcept { return On() ? attempt / attempts : 0u; }
    // The attempts from this one to the end of its collection.
    std::uint64_t Left(std::uint64_t attempt) const noexcept {
        return On() ? attempts - attempt % attempts : std::numeric_limits<std::uint64_t>::max();
    }
};

// A thread that makes no more attempts.
inline constexpr std::uint64_t kNoCollection = std::numeric_limits<std::uint64_t>::max();

// A search's best (BestIteration) as the pool compares it.
template <class Best>
std::optional<SearchLiveUpdate> CollectedBest(const Best &best) {
    if (!best.evaluation) return std::nullopt;
    SearchLiveUpdate live;
    live.winnerSource = best.source;
    live.winningIterationIndex = best.iterationIndex;
    live.winningMutationCount = best.mutationCount;
    live.bestScore = best.evaluation->score;
    live.bestEvaluationTimeMs = best.evaluation->timeMs;
    live.bestEvaluationDescription = best.evaluation->description;
    live.bestInputs = best.inputs;
    live.objectiveScores = best.evaluation->objectiveScores;
    live.metricValues = best.evaluation->metricValues;
    return live;
}

// The threads of a CPU pool change their base together: a thread that reaches a collection waits until every other one
// has made its attempts of the collections before. So the result does not depend on the number of threads or their speed.
class CollectingThreads {
public:
    using Inputs = std::vector<SandboxInputEvent>;
    // The base from the threads' bests, in the threads' order; nullopt: no attempt was better than the search's base.
    using Choose = std::function<std::optional<Inputs>(const std::vector<std::optional<SearchLiveUpdate>> &)>;

    CollectingThreads(std::uint32_t threads, Choose choose)
        : at_(threads, 0u), bests_(threads), choose_(std::move(choose)) {}

    // `thread` is about to make its first attempt of `collection` (kNoCollection: it makes no more), with the best of
    // its own so far. The collection's base, or nullopt: the one the search began with (or it was given up).
    std::optional<Inputs> Enter(std::uint32_t thread, std::uint64_t collection, std::optional<SearchLiveUpdate> best,
                                const std::function<bool()> &giveUp) {
        std::unique_lock<std::mutex> lock(lock_);
        if (best) bests_[thread] = std::move(best);
        at_[thread] = std::max(at_[thread], collection);
        Advance();
        if (collection == kNoCollection) return std::nullopt;
        while (open_ < collection) {
            changed_.wait_for(lock, std::chrono::milliseconds(20));
            if (open_ < collection && giveUp()) return std::nullopt;
        }
        return base_;
    }

    void Leave(std::uint32_t thread) {
        const std::lock_guard<std::mutex> lock(lock_);
        at_[thread] = kNoCollection;
        Advance();
    }

private:
    void Advance() {
        const std::uint64_t first = *std::min_element(at_.begin(), at_.end());
        if (first <= open_ || first == kNoCollection) return;
        // (no thread is making an attempt: each has reached this collection or a later one)
        base_ = choose_(bests_);
        open_ = first;
        changed_.notify_all();
    }

    std::mutex lock_;
    std::condition_variable changed_;
    std::uint64_t open_ = 0u;
    std::vector<std::uint64_t> at_;
    std::vector<std::optional<SearchLiveUpdate>> bests_;
    std::optional<Inputs> base_;
    Choose choose_;
};

}  // namespace forevertas

#endif
