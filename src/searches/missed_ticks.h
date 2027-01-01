#ifndef FOREVERTAS_SEARCHES_MISSED_TICKS_H
#define FOREVERTAS_SEARCHES_MISSED_TICKS_H

#include <cstdint>
#include <optional>
#include <utility>

#include <forevervalidator/experimental/physics_sandbox.h>

namespace forevertas {

// Whether it is worth it to let ticks pass that a session then misses
// (IterationEvaluationSession::MissesTicks): if too many have to run again,
// only now and then an attempt tries.
struct MissedTicks {
    std::uint64_t passed = 0u;
    std::uint64_t repeated = 0u;
    std::uint32_t attempts = 0u;

    // Asked once an attempt.
    bool ArePassed() {
        if (passed > 100000u) {
            passed /= 2u;
            repeated /= 2u;
        }
        return repeated * 3u <= passed + 500u || ++attempts % 32u == 0u;
    }
};

// The last two states of every few ticks of an attempt, to run again from.
class LatelyKept {
public:
    struct Kept {
        std::optional<forevervalidator::experimental::PhysicsSandboxState> state;
        std::uint64_t timeMs = 0u;
    };

    void Clear() { kept_[0].state = kept_[1].state = std::nullopt; }
    bool Wants(std::uint64_t timeMs, std::uint32_t tickDurationMs) const {
        const Kept &latest = Latest();
        return !latest.state || timeMs >= latest.timeMs + std::uint64_t{16u} * tickDurationMs;
    }
    void Keep(forevervalidator::experimental::PhysicsSandboxState state, std::uint64_t timeMs) {
        Kept &oldest = &Latest() == &kept_[0] ? kept_[1] : kept_[0];
        oldest.state = std::move(state);
        oldest.timeMs = timeMs;
    }
    // The latest one not after this time, if any.
    const Kept *Before(std::uint64_t timeMs) const {
        const Kept &latest = Latest();
        const Kept &other = &latest == &kept_[0] ? kept_[1] : kept_[0];
        for (const Kept *const kept : {&latest, &other}) {
            if (kept->state && kept->timeMs <= timeMs) return kept;
        }
        return nullptr;
    }

private:
    const Kept &Latest() const {
        return !kept_[0].state || (kept_[1].state && kept_[1].timeMs > kept_[0].timeMs) ? kept_[1] : kept_[0];
    }

    Kept kept_[2];
};

}  // namespace forevertas

#endif
