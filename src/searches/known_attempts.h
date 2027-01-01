#ifndef FOREVERTAS_SEARCHES_KNOWN_ATTEMPTS_H
#define FOREVERTAS_SEARCHES_KNOWN_ATTEMPTS_H

#include "mutations/input_mutator.h"
#include "searches/search_algorithm.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace forevertas {

// What came of an attempt that improved nothing. The same inputs give it
// again, as long as the attempts change the same inputs and the best to beat
// is the same.
struct KnownAttempt {
    // With fewer inputs an equal score wins.
    std::size_t inputCount = 0u;
    std::uint64_t evaluatorCalls = 0u;
    // As SearchRunControl::attemptCompleted got it, if there is one.
    std::optional<SearchLiveUpdate> completed;
};

// The attempts of one thread that came more than once: a pass with few
// choices (deletions, small changes of few inputs) draws the same again and
// again.
class KnownAttempts final {
public:
    // Other inputs are changed from here on, or there is another best.
    void Forget() { ++generation_; }

    // The attempt that is about to run, if it is known. If it is not, Keep()
    // makes it so once it ran.
    const KnownAttempt *Find(const MutationResult &attempt);
    void Keep(KnownAttempt known);

private:
    struct Slot {
        std::uint64_t hash = 0u;
        // Of the attempt's result, 0 without one.
        std::uint64_t generation = 0u;
        bool isPatch = false;
        MutationWindowPatch inputs;
        KnownAttempt known;
    };

    std::vector<Slot> slots_;
    std::uint64_t generation_ = 1u;
    // The attempt that Find() did not know but saw before.
    Slot *repeated_ = nullptr;
};

}  // namespace forevertas

#endif
