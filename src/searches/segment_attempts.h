#ifndef FOREVERTAS_SEARCHES_SEGMENT_ATTEMPTS_H
#define FOREVERTAS_SEARCHES_SEGMENT_ATTEMPTS_H

#include "mutations/input_mutator.h"
#include "searches/tree_search.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace forevertas {

// How Tree and Adaptive search draw their attempts when the conditions read
// the last improvement's car (docs/CONDITIONS.md). Attempt number k is drawn
// from k, the inputs it starts from and the number of segments it changes,
// and from nothing else, so every engine, thread count and device list makes
// the same attempts and accepts the same ones. The graphics cards' own
// generator (ForeverValidator, cuda_search_segments.cuh) draws them the same
// way, event for event.

// The number of segments an attempt changes.
class SegmentSchedule final {
public:
    SegmentSchedule(std::uint32_t segmentCount, const TreeSearchSettings &settings);

    // For the attempt made after that many attempts without an improvement
    // (0: the first one after an improvement, or after the base).
    std::uint32_t ChangedSegments(std::uint64_t attemptsSinceImprovement) const;
    // How many attempts from that one on change the same number of segments,
    // while none of them improves.
    std::uint64_t AttemptsAtThisCount(std::uint64_t attemptsSinceImprovement) const;

private:
    std::uint32_t segmentCount_ = 1u;
    std::uint32_t changedCount_ = 1u;
    // Adaptive: the attempts without improvement after which the number of
    // changed segments doubles. 0 for Tree, which keeps its number.
    std::uint64_t attemptsPerCount_ = 0u;
};

// The attempts since the improvement (or the base) the search is at.
std::uint64_t AttemptsSinceImprovement(
        std::uint64_t attempt,
        std::optional<std::uint64_t> improvedAt,
        std::uint64_t firstAttempt);

// Draws the attempts on the CPU. One per search thread: the passes keep
// caches.
class SegmentAttempts final {
public:
    SegmentAttempts(const InputMutator &mutator,
                    std::vector<MutationTimeRange> segments,
                    std::uint32_t tickDurationMs,
                    std::int64_t mutableFromTimeMs);

    MutationResult Draw(const std::vector<SandboxInputEvent> &baseline,
                        std::uint64_t attempt,
                        std::uint32_t changedSegments,
                        bool pruneRedundantAnalogInsertions) const;

private:
    std::vector<MutationTimeRange> segments_;
    // passes_[segment][pass], nullptr where the pass does not reach in
    std::vector<std::vector<std::unique_ptr<InputMutator>>> passes_;
    std::uint64_t selectionSeed_ = 0u;
    std::uint32_t tickDurationMs_ = 10u;
    std::int64_t mutableFromTimeMs_ = 0;
};

}  // namespace forevertas

#endif
