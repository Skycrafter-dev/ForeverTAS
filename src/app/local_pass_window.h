#ifndef FOREVERTAS_APP_LOCAL_PASS_WINDOW_H
#define FOREVERTAS_APP_LOCAL_PASS_WINDOW_H

#include "app/local_pass_subset.h"
#include "app/replay_event_reference.h"

#include <optional>

namespace forevertas::app {

enum class LocalWindowNavigation { None, Start, End };

// Language fills only typed references. Values are resolved against one
// selected run and one ordered native pass collection before any UI motion.
struct LocalPassWindowPlan {
    std::optional<LocalPassCapability> capability;
    bool preserveFirstMatch = false;
    int startMs = 0;
    std::optional<ReplayEventReference> startEvent;
    std::optional<ReplayEventReference> endEvent;
    bool endAtStartEvent = false;  // “that checkpoint”, the anchor before any start offset
    // App-side only (never from language): a fixed end on the run's clock. Set when an open end ("from 8 s")
    // meant the finish and the selected run does not reach it: the window then ends at the search end.
    std::optional<qint64> endMs;
    LocalWindowNavigation navigation = LocalWindowNavigation::None;

    bool operator==(const LocalPassWindowPlan &b) const {
        const auto sameCapability = (!capability && !b.capability) ||
            (capability && b.capability && capability->channel == b.capability->channel &&
             capability->access == b.capability->access);
        return sameCapability && preserveFirstMatch == b.preserveFirstMatch && startMs == b.startMs &&
               startEvent == b.startEvent && endEvent == b.endEvent && endAtStartEvent == b.endAtStartEvent &&
               endMs == b.endMs && navigation == b.navigation;
    }

    LocalPassSubsetQuery subset() const {
        LocalPassSubsetQuery query;
        query.allExplicit = true;
        query.capability = capability;
        if (preserveFirstMatch) query.exclude.push_back({LocalPassOrdinalDomain::CapabilityOrder, 1, 1});
        return query;
    }
};

enum class LocalPassWindowStatus { Ready, Ambiguous, Missing, Invalid, Stale };

struct LocalPassWindowRange {
    LocalPassWindowStatus status = LocalPassWindowStatus::Invalid;
    qint64 from = 0;
    qint64 to = 0;
    std::optional<ReplayEventResolution> startBound;
    std::optional<ReplayEventResolution> endBound;
};

inline std::optional<qint64> LocalWindowDestination(const LocalPassWindowPlan &plan,
                                                     const LocalPassWindowRange &range) {
    if (range.status != LocalPassWindowStatus::Ready) return {};
    if (plan.navigation == LocalWindowNavigation::Start) return range.from;
    if (plan.navigation == LocalWindowNavigation::End) return range.to;
    return {};
}

inline LocalPassWindowRange BindLocalPassWindowRange(
        const LocalPassWindowPlan &plan, const ReplayEventSnapshot &run,
        const LocalPassWindowRange *prior = nullptr) {
    using E = ReplayEventStatus;
    using S = LocalPassWindowStatus;
    LocalPassWindowRange result;
    if (run.tickMs <= 0 || run.durationMs < 0 || plan.startMs < 0 ||
        (plan.startEvent && plan.startMs != 0) || (plan.endAtStartEvent && !plan.startEvent) ||
        int(plan.endAtStartEvent) + int(plan.endEvent.has_value()) + int(plan.endMs.has_value()) != 1 ||
        (plan.preserveFirstMatch && !plan.capability))
        return result;
    if (prior && (prior->status != S::Ready ||
        prior->startBound.has_value() != plan.startEvent.has_value() ||
        prior->endBound.has_value() != plan.endEvent.has_value())) {
        result.status = S::Stale;
        return result;
    }
    const auto resolve = [&](const ReplayEventReference &definition,
                             const std::optional<ReplayEventResolution> *stored) {
        if (!stored) return ResolveReplayEvent(definition, run);
        if (!*stored || (**stored).reference != definition) {
            ReplayEventResolution stale;
            stale.status = E::Stale;
            stale.issue = ReplayEventIssue::ReplayChanged;
            return stale;
        }
        return RevalidateReplayEvent(**stored, run);
    };
    const auto failed = [&](const ReplayEventResolution &value) {
        if (value.status == E::Unique && value.timeMs) return false;
        result.status = value.status == E::Ambiguous ? S::Ambiguous : value.status == E::Missing ? S::Missing :
                        value.status == E::Stale ? S::Stale : S::Invalid;
        return true;
    };
    result.from = plan.startMs;
    if (plan.startEvent) {
        auto bound = resolve(*plan.startEvent, prior ? &prior->startBound : nullptr);
        if (failed(bound)) return result;
        result.from = *bound.timeMs;
        result.startBound = std::move(bound);
    }
    if (plan.endAtStartEvent) {
        // A spoken definite ref copies the exact occurrence, not a second
        // lookup of its display number (which may repeat on another lap).
        if (!result.startBound->sourceTimeMs) return result;
        const auto sample = *result.startBound->sourceTimeMs;
        result.to = sample - sample % run.tickMs;
    } else if (plan.endMs) {
        result.to = *plan.endMs;
    } else {
        auto bound = resolve(*plan.endEvent, prior ? &prior->endBound : nullptr);
        if (failed(bound)) return result;
        result.to = *bound.timeMs;
        result.endBound = std::move(bound);
    }
    // A fixed end (the search end) may lie past the run's last frame: the run stopped before the search does.
    if (result.from < 0 || (!plan.endMs && result.to > run.durationMs) || result.from >= result.to ||
        result.from % run.tickMs || result.to % run.tickMs) return result;
    result.status = prior && (result.from != prior->from || result.to != prior->to) ? S::Stale : S::Ready;
    return result;
}

}  // namespace forevertas::app

#endif
