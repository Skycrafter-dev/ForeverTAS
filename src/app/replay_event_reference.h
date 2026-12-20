#ifndef FOREVERTAS_APP_REPLAY_EVENT_REFERENCE_H
#define FOREVERTAS_APP_REPLAY_EVENT_REFERENCE_H

// A reference to a pickup or actual finish on the selected run, not to the
// map's checkpoint geometry or the next navigation mark. No parser, viewer,
// mutation or I/O.
// On the UI thread copy selectedRun()->checkpointSplits (the full list, not
// checkpointSplits(), which only exposes the part up to the playhead).
#include <QString>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

namespace forevertas::app {

enum class ReplayEventKind { Only, Current, Next, Previous, First, Last, Number, Finish, Ordinal };

struct ReplayEventReference {
    ReplayEventKind kind = ReplayEventKind::Only;
    int number = 0;       // Number: displayed CP index. Ordinal: 1-based position among pickups.
    qint64 offsetMs = 0;  // signed, relative to the event's seek tick; "just before" is -tickMs.
    bool operator==(const ReplayEventReference &b) const {
        return kind == b.kind && number == b.number && offsetMs == b.offsetMs;
    }
    bool operator!=(const ReplayEventReference &b) const { return !(*this == b); }
};

// Scoped to a single viewer. The owner must also check its live request
// ticket, tab/TAS, base/setup revision, search serial and human-takeover guard.
// A reloaded map or replacement of "preview"/"best" invalidates the binding
// even if the run ID and pickup times happen to have survived.
struct ReplayEventIdentity {
    QString runId;
    quint64 loadSerial = 0;
    quint64 runRevision = 0;
    bool operator==(const ReplayEventIdentity &b) const {
        return runId == b.runId && loadSerial == b.loadSerial && runRevision == b.runRevision;
    }
    bool operator!=(const ReplayEventIdentity &b) const { return !(*this == b); }
};

struct ReplayEventSplit {
    quint32 index = 0;
    qint64 timeMs = 0;
    bool isFinish = false;
    bool hasRecordedFinishTime = false;  // the native finish clock, not a sampled completion frame
};

struct ReplayEventSnapshot {
    ReplayEventIdentity identity;
    qint64 currentMs = 0;   // may lie between ticks during playback
    qint64 durationMs = 0;  // selected run, not search horizon
    qint64 tickMs = 10;
    std::vector<ReplayEventSplit> splits;
};

struct ReplayEventCandidate {
    quint64 ordinal = 0;    // 1-based position among non-finish pickups; 0 for Finish
    quint32 index = 0;      // displayed checkpoint number, possibly repeated; 0 for Finish
    qint64 timeMs = 0;      // source marker, before a seek-grid conversion or offset
    bool hasRecordedFinishTime = false;
    bool operator==(const ReplayEventCandidate &b) const {
        return ordinal == b.ordinal && index == b.index && timeMs == b.timeMs &&
               hasRecordedFinishTime == b.hasRecordedFinishTime;
    }
};

enum class ReplayEventStatus { Unique, Ambiguous, Missing, Invalid, Stale };

enum class ReplayEventIssue {
    None, BadSnapshot, BadReference, BadSplit, UnalignedOffset, OutsideRun, UnknownChoice, ReplayChanged, NoFinish
};

inline constexpr std::size_t kReplayEventChoiceLimit = 6;

struct ReplayEventResolution {
    ReplayEventStatus status = ReplayEventStatus::Invalid;
    ReplayEventIssue issue = ReplayEventIssue::BadSnapshot;
    std::optional<qint64> timeMs;  // only Unique; target time on the native clock
    std::vector<ReplayEventCandidate> candidates;
    quint64 matchCount = 0;       // before the choice list is bounded
    std::optional<quint64> selectedOrdinal;
    ReplayEventReference reference;
    ReplayEventIdentity identity;
    qint64 originMs = 0;
    qint64 durationMs = 0;
    qint64 tickMs = 0;
    std::optional<qint64> sourceTimeMs;  // only Unique; source marker, even off-grid Finish
    std::optional<qint64> exactFinishTimeMs;  // only a native recorded Finish, never sampled fallback
};

namespace replay_event_detail {

inline ReplayEventResolution Failure(ReplayEventIssue issue) {
    ReplayEventResolution result;
    result.issue = issue;
    if (issue == ReplayEventIssue::ReplayChanged) result.status = ReplayEventStatus::Stale;
    return result;
}

inline ReplayEventResolution Select(ReplayEventResolution result, const ReplayEventCandidate &candidate) {
    const auto offset = result.reference.offsetMs;
    // The finish clock may lie between frames and even after the last
    // sample in that tick. Seek to its containing tick, never round into a
    // later frame or silently treat an unfinished timeline as a finish.
    const auto seekAnchor = candidate.timeMs - candidate.timeMs % result.tickMs;
    // Test bounds before adding, even for an offset at a signed integer limit.
    if (offset < -seekAnchor || offset > result.durationMs - seekAnchor)
        return Failure(ReplayEventIssue::OutsideRun);
    result.status = ReplayEventStatus::Unique;
    result.selectedOrdinal = candidate.ordinal;
    result.sourceTimeMs = candidate.timeMs;
    if (candidate.hasRecordedFinishTime) result.exactFinishTimeMs = candidate.timeMs;
    result.timeMs = seekAnchor + offset;
    return result;
}

inline ReplayEventResolution ResolveAt(const ReplayEventReference &ref, const ReplayEventSnapshot &run,
                                       qint64 originMs) {
    using Kind = ReplayEventKind;
    using Issue = ReplayEventIssue;
    if (run.identity.runId.isEmpty() || !run.identity.loadSerial || !run.identity.runRevision ||
        run.tickMs <= 0 || run.durationMs < 0 || run.currentMs < 0 || run.currentMs > run.durationMs ||
        originMs < 0 || originMs > run.durationMs)
        return Failure(Issue::BadSnapshot);
    const bool indexed=ref.kind==Kind::Number || ref.kind==Kind::Ordinal;
    if (ref.kind < Kind::Only || ref.kind > Kind::Ordinal ||
        (indexed ? ref.number <= 0 : ref.number != 0))
        return Failure(Issue::BadReference);
    if (ref.offsetMs % run.tickMs != 0) return Failure(Issue::UnalignedOffset);

    ReplayEventResolution result;
    result.reference = ref;
    result.identity = run.identity;
    result.originMs = originMs;
    result.durationMs = run.durationMs;
    result.tickMs = run.tickMs;
    result.issue = Issue::None;
    // "The second checkpoint" counts non-finish pickups in time order,
    // not the map's CP labels. Identify the tick first, then validate the
    // whole run and include every tied pickup, even one before the ordinal.
    std::optional<qint64> ordinalTick;
    if (ref.kind==Kind::Ordinal) {
        auto remaining=ref.number;
        for (const auto &split : run.splits) {
            if (!split.isFinish && --remaining==0) {
                ordinalTick=split.timeMs;
                break;
            }
        }
    }
    qint64 previous = -1;
    quint64 ordinal = 0;
    for (const auto &split : run.splits) {
        if (split.isFinish) {
            if (ref.kind != Kind::Finish) continue;
            // Trust the actual finish marker, not run duration. A native
            // finish at 19099 ms is valid with a terminal sample at 19090.
            if (split.index || split.timeMs < 0 || result.matchCount ||
                split.timeMs - split.timeMs % run.tickMs > run.durationMs)
                return Failure(Issue::BadSplit);
            result.candidates.push_back({0, 0, split.timeMs, split.hasRecordedFinishTime});
            result.matchCount = 1;
            continue;
        }
        if (!split.index || split.hasRecordedFinishTime || split.timeMs < previous || split.timeMs < 0 ||
            split.timeMs > run.durationMs || split.timeMs % run.tickMs != 0)
            return Failure(Issue::BadSplit);
        previous = split.timeMs;
        ++ordinal;
        if (ref.kind == Kind::Finish ||
            (ref.kind == Kind::Number && split.index != static_cast<quint32>(ref.number)) ||
            (ref.kind == Kind::Ordinal && (!ordinalTick || split.timeMs != *ordinalTick)) ||
            (ref.kind == Kind::Current && split.timeMs != originMs) ||
            (ref.kind == Kind::Next && split.timeMs <= originMs) ||
            (ref.kind == Kind::Previous && split.timeMs >= originMs))
            continue;

        // Direction selects a time group, never an arbitrary first entry
        // among simultaneous pickups. Repeated numbers likewise need a choice.
        if (!result.candidates.empty() && split.timeMs != result.candidates.front().timeMs) {
            if (ref.kind == Kind::Next || ref.kind == Kind::First) continue;
            if (ref.kind == Kind::Previous || ref.kind == Kind::Last) {
                result.candidates.clear();
                result.matchCount = 0;
            }
        }
        ++result.matchCount;
        if (result.candidates.size() < kReplayEventChoiceLimit)
            result.candidates.push_back({ordinal, split.index, split.timeMs});
    }
    if (result.matchCount == 1) {
        const auto candidate = result.candidates.front();
        return Select(std::move(result), candidate);
    }
    result.status = result.matchCount ? ReplayEventStatus::Ambiguous : ReplayEventStatus::Missing;
    if (ref.kind == Kind::Finish) result.issue = Issue::NoFinish;
    return result;
}

}  // namespace replay_event_detail

inline ReplayEventResolution ResolveReplayEvent(const ReplayEventReference &ref, const ReplayEventSnapshot &run) {
    return replay_event_detail::ResolveAt(ref, run, run.currentMs);
}

// Recheck on the UI thread just before using a bound time. Use the original
// cursor for relative references: the playhead may have advanced naturally
// or have been moved by our own preview. The caller still owns input, ticket
// and preview checks. Never accept an arbitrary time/ordinal from the UI.
inline ReplayEventResolution RevalidateReplayEvent(const ReplayEventResolution &bound,
                                                   const ReplayEventSnapshot &run,
                                                   std::optional<quint64> selectedOrdinal = std::nullopt) {
    using namespace replay_event_detail;
    using Status = ReplayEventStatus;
    using Issue = ReplayEventIssue;
    if (bound.status != Status::Unique && bound.status != Status::Ambiguous)
        return Failure(Issue::ReplayChanged);
    if (run.identity != bound.identity || run.tickMs != bound.tickMs || run.durationMs != bound.durationMs)
        return Failure(Issue::ReplayChanged);
    auto fresh = ResolveAt(bound.reference, run, bound.originMs);
    if (fresh.matchCount != bound.matchCount || fresh.candidates != bound.candidates ||
        (fresh.status != Status::Unique && fresh.status != Status::Ambiguous))
        return Failure(Issue::ReplayChanged);
    if (selectedOrdinal && bound.status != Status::Ambiguous) return Failure(Issue::UnknownChoice);
    const auto choice = selectedOrdinal ? selectedOrdinal : bound.selectedOrdinal;
    if (fresh.status == Status::Ambiguous && choice) {
        const auto match = std::find_if(fresh.candidates.begin(), fresh.candidates.end(),
                [&](const ReplayEventCandidate &candidate) { return candidate.ordinal == *choice; });
        if (match == fresh.candidates.end()) return Failure(Issue::UnknownChoice);
        const auto picked = *match;
        fresh = Select(std::move(fresh), picked);
    }
    if (!selectedOrdinal && (fresh.status != bound.status || fresh.selectedOrdinal != bound.selectedOrdinal ||
                             fresh.timeMs != bound.timeMs || fresh.sourceTimeMs != bound.sourceTimeMs ||
                             fresh.exactFinishTimeMs != bound.exactFinishTimeMs))
        return Failure(Issue::ReplayChanged);
    return fresh;
}

}  // namespace forevertas::app
#endif
