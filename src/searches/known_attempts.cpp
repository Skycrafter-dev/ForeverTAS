#include "searches/known_attempts.h"

#include "mutations/input_event_utils.h"

#include <algorithm>
#include <utility>

namespace forevertas {
namespace {

constexpr std::size_t kSlots = 4096u;
// Beyond these, looking an attempt up costs too much of running it.
constexpr std::size_t kMostInputs = 4096u;

std::uint64_t Mixed(std::uint64_t hash, std::uint64_t value) {
    hash = (hash ^ value) * 0x9e3779b97f4a7c15u;
    return hash ^ (hash >> 32u);
}

std::uint64_t HashOf(bool isPatch, std::int64_t minimumTimeMs, std::int64_t maximumTimeMs,
                     const std::vector<SandboxInputEvent> &events) {
    std::uint64_t hash = Mixed(isPatch ? 1u : 2u, static_cast<std::uint64_t>(minimumTimeMs));
    hash = Mixed(hash, static_cast<std::uint64_t>(maximumTimeMs));
    for (const SandboxInputEvent &event : events) {
        hash = Mixed(hash, static_cast<std::uint64_t>(event.timeMs));
        const bool isAnalog = event.value.kind ==
                forevervalidator::experimental::PhysicsSandboxInputValueKind::Analog;
        hash = Mixed(hash, (static_cast<std::uint64_t>(event.action) << 33u) |
                                   (isAnalog ? (std::uint64_t{1} << 32u) |
                                                       static_cast<std::uint32_t>(event.value.analog)
                                             : static_cast<std::uint64_t>(event.value.switchState)));
    }
    return hash;
}

}  // namespace

const KnownAttempt *KnownAttempts::Find(const MutationResult &attempt) {
    repeated_ = nullptr;
    const bool isPatch = attempt.windowPatch.has_value();
    const std::vector<SandboxInputEvent> &events = isPatch ? attempt.windowPatch->events : attempt.inputs;
    if (events.size() > kMostInputs) return nullptr;
    const std::int64_t minimumTimeMs = isPatch ? attempt.windowPatch->minimumTimeMs : 0;
    const std::int64_t maximumTimeMs = isPatch ? attempt.windowPatch->maximumTimeMs : 0;
    const std::uint64_t hash = HashOf(isPatch, minimumTimeMs, maximumTimeMs, events);
    if (slots_.empty()) slots_.resize(kSlots);
    Slot &slot = slots_[hash % kSlots];
    if (slot.hash != hash) {
        // Most passes never draw the same twice: only the hash is kept.
        slot.hash = hash;
        slot.generation = 0u;
        return nullptr;
    }
    if (slot.generation == generation_ && slot.isPatch == isPatch && slot.inputs.minimumTimeMs == minimumTimeMs &&
        slot.inputs.maximumTimeMs == maximumTimeMs &&
        std::equal(events.begin(), events.end(), slot.inputs.events.begin(), slot.inputs.events.end(),
                   SameInputEvent)) {
        return &slot.known;
    }
    slot.generation = 0u;
    slot.isPatch = isPatch;
    slot.inputs.minimumTimeMs = minimumTimeMs;
    slot.inputs.maximumTimeMs = maximumTimeMs;
    slot.inputs.events = events;
    repeated_ = &slot;
    return nullptr;
}

void KnownAttempts::Keep(KnownAttempt known) {
    if (repeated_ == nullptr) return;
    repeated_->known = std::move(known);
    repeated_->generation = generation_;
    repeated_ = nullptr;
}

}  // namespace forevertas
