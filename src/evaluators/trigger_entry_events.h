#ifndef FOREVERTAS_EVALUATORS_TRIGGER_ENTRY_EVENTS_H
#define FOREVERTAS_EVALUATORS_TRIGGER_ENTRY_EVENTS_H

#include "conditions/condition_program.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace forevertas {

struct TriggerTraceFrame {
    std::int64_t timeMs = 0;
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

struct TriggerEntryEvent {
    std::size_t trigger = 0u;       // index in the shared trigger definitions
    std::size_t occurrence = 0u;    // 0 is its first entry, never a stay inside
    double timeMs = 0.0;
};

// Derivation from recorded physics ticks only. Uses the same interpolated
// box/shape segment hit as the search targets, with no synthetic entry from
// an already-inside starting sample and no interpolation over missing ticks.
std::vector<TriggerEntryEvent> TriggerEntryEvents(
        const ConditionTriggers &triggers,
        const std::vector<TriggerTraceFrame> &frames,
        std::uint32_t tickDurationMs,
        const std::atomic_bool *cancel = nullptr);

}  // namespace forevertas

#endif
