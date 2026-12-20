#ifndef FOREVERTAS_APP_LOCAL_PLAN_LEDGER_H
#define FOREVERTAS_APP_LOCAL_PLAN_LEDGER_H

#include "app/local_pass_window.h"
#include "app/local_result_discovery.h"

#include <optional>
#include <utility>

namespace forevertas::app {

// Owner-thread native projections, not transcript values, path selectors,
// UI-found objects or authority to run an operation.
struct LocalPlanTab {
    quint64 lease = 0;    // live utterance/command ownership generation
    QString tabId, tasId, mapKey;
    int baseRevision = -1;
    quint64 setupRevision = 0, searchSerial = 0;
    QByteArray setupToken; // fingerprint of exact native setup
    bool valid() const;
    bool operator==(const LocalPlanTab &) const;
    bool operator!=(const LocalPlanTab &o) const { return !(*this == o); }
};
enum class LocalPlanReplayRole { NativeSelected, SettledInputPreview, CompletedHistory };
struct LocalPlanReplayPin {
    LocalPlanReplayRole role = LocalPlanReplayRole::NativeSelected;
    ReplayEventIdentity identity;
    quint64 previewSerial = 0; // if input preview, the exact settled build
    QByteArray inputToken;     // source fingerprint, never input bytes
    bool valid() const;
    bool operator==(const LocalPlanReplayPin &) const;
};
struct LocalPlanObservation {
    LocalPlanTab tab;
    LocalPlanReplayPin pin;
    ReplayEventSnapshot replay;
    bool allowed = false;  // adapter already checked human/modal/runtime guards
    bool playing = false;
    bool hasReplay() const;
};

struct LocalPlanHistoryPin {
    LocalResultRef result;  // already uniquely resolved as completed local History
    QByteArray inputToken;
    quint64 selectionVersion = 0; // explicit native row, not an auto-follow row
    bool valid() const;
    bool operator==(const LocalPlanHistoryPin &) const;
};
struct LocalPlanCreatedCopy {
    LocalPlanHistoryPin source;
    LocalPlanTab destination;  // native creation callback, not current-tab lookup
};

enum class LocalPlanStage { EditWindows, OpenCopy, AwaitReplay, ChoosePickup, Seek, Play, ReadBack, Compare, Done, Failed };
enum class LocalPlanIssue { None, Stale, Invalid, Missing, Cancelled, Unverified };
enum class LocalPlanEffect { None, Verified, Unverified, Restored };
// This must come from the corresponding native operation, not a guess
// that another actor's matching value was produced by this plan.
enum class LocalPlanNativeAck { None, Applied, Uncertain };
struct LocalPlanOutcome {
    LocalPlanStage stage;
    LocalPlanIssue issue = LocalPlanIssue::None;
    LocalPlanEffect copyOpened = LocalPlanEffect::None;
    LocalPlanEffect windowsEdited = LocalPlanEffect::None;
    LocalPlanEffect seek = LocalPlanEffect::None; // verified position, not presumed movement
    LocalPlanEffect playbackStarted = LocalPlanEffect::None;
    bool readVerified = false;
    bool awaitingNativeReceipt = false;
};

struct LocalPlanPlaybackRestore { qint64 timeMs; bool playing; };

// Bounded native shapes, not a generic action list. An admission is only
// a check for immediate use; the adapter owns presentation and native I/O.
class LocalPlanLedger {
public:
    static std::optional<LocalPlanLedger> WindowThenSeek(const LocalPlanObservation &origin,
        const LocalPassWindowPlan &, const QByteArray &expectedSetup, bool eligiblePasses, bool readBack = false);
    static std::optional<LocalPlanLedger> CopyThenSeek(const LocalPlanObservation &origin,
        const LocalPlanHistoryPin &, const ReplayEventReference &, bool readBack = false);
    static std::optional<LocalPlanLedger> SeekThenPlay(const LocalPlanObservation &,
        const ReplayEventResolution &alreadyBound);
    static std::optional<LocalPlanLedger> Compare(const LocalPlanObservation &, const ReplayEventReference &,
        const LocalPlanObservation &, const ReplayEventReference &);

    LocalPlanOutcome outcome() const;
    const std::optional<LocalPlanTab> &destination() const { return destination_; }
    const std::optional<ReplayEventResolution> &pickups() const { return event_; }
    std::optional<qint64> windowStart() const;
    std::optional<qint64> windowEnd() const;

    bool canEditWindows(const LocalPlanObservation &before) const;
    bool admitWindowWrite(const LocalPlanObservation &before);
    // If native work may have occurred but read-back cannot prove its
    // postcondition, record uncertainty, never "no edit".
    bool recordWindowWrite(const LocalPlanObservation &after, LocalPlanNativeAck);
    bool canOpenCopy(const LocalPlanObservation &, const LocalPlanHistoryPin &) const;
    bool admitCopy(const LocalPlanObservation &, const LocalPlanHistoryPin &);
    bool recordCopy(const LocalPlanCreatedCopy &);
    void recordCopyWithoutIdentity(LocalPlanNativeAck);
    bool settleCopiedReplay(const LocalPlanObservation &); // may still be loading
    bool choosePickup(const LocalPlanObservation &, quint64 offeredOrdinal);
    std::optional<qint64> seekTarget(const LocalPlanObservation &) const;
    std::optional<qint64> admitSeek(const LocalPlanObservation &);
    bool recordSeek(const LocalPlanObservation &after, LocalPlanNativeAck);
    bool admitPlay(const LocalPlanObservation &before);
    bool recordPlay(const LocalPlanObservation &immediateAfter, LocalPlanNativeAck);
    std::optional<LocalPlanPlaybackRestore> admitSeekRestore(const LocalPlanObservation &before);
    bool recordSeekRestore(const LocalPlanObservation &immediateAfter, LocalPlanNativeAck);
    bool verifyReadBack(const LocalPlanObservation &);
    std::optional<std::pair<qint64, qint64>> comparisonTargets(
        const LocalPlanObservation &, const LocalPlanObservation &) const;
    bool verifyComparison(const LocalPlanObservation &, const LocalPlanObservation &,
                          std::pair<qint64, qint64> sampled);
    void abandon(LocalPlanIssue);
    void cancel() { abandon(LocalPlanIssue::Cancelled); }

    // Only while the original setup edit is still owned. Never close or
    // delete a created copy or rewind playback.
    bool canRestoreWindows(const LocalPlanObservation &) const;
    bool admitWindowRestore(const LocalPlanObservation &);
    bool recordWindowRestore(const LocalPlanObservation &after, LocalPlanNativeAck);

private:
    struct Binding {
        LocalPlanTab tab;
        LocalPlanReplayPin replay;
        bool matches(const LocalPlanObservation &) const;
    };
    explicit LocalPlanLedger(const LocalPlanObservation &origin, LocalPlanStage stage)
        : original_{origin.tab, origin.pin}, active_(original_), outcome_{stage} {}
    bool fail(LocalPlanIssue);
    bool acceptsWindowClock(const LocalPlanObservation &) const;
    std::optional<qint64> boundSeekTarget(const LocalPlanObservation &) const;
    enum class Pending { None, Window, Copy, Seek, Play, Restore, RestoreSeek };
    Pending pending_ = Pending::None;
    std::optional<qint64> admittedSeek_, admittedPlay_;
    std::optional<LocalPlanPlaybackRestore> priorPlayback_;
    Binding original_;
    Binding active_;
    std::optional<Binding> other_;
    std::optional<LocalPlanTab> destination_;
    std::optional<LocalPlanHistoryPin> history_;
    std::optional<LocalPassWindowPlan> window_;
    std::optional<LocalPassWindowRange> clocks_;
    std::optional<ReplayEventReference> copyReference_;
    std::optional<ReplayEventResolution> event_, secondEvent_;
    QByteArray expectedSetup_;
    bool readBack_ = false;
    bool playAfterSeek_ = false;
    LocalPlanOutcome outcome_;
};

} // namespace forevertas::app
#endif
