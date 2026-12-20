#ifndef FOREVERTAS_APP_LOCAL_CHECKPOINT_COMPARISON_H
#define FOREVERTAS_APP_LOCAL_CHECKPOINT_COMPARISON_H

#include "app/local_result_discovery.h"
#include "app/replay_event_reference.h"

#include <optional>
#include <vector>

namespace forevertas::viewer { struct RaceViewerFrame; }
namespace forevertas::app {

class TabManager;

enum class LocalPickupClockState { Observed, Missing, Unreliable };
struct LocalPickupClock {
    LocalPickupClockState status=LocalPickupClockState::Missing;
    std::optional<qint64> timeMs;
};
LocalPickupClock ReadObservedSingleCheckpoint(const std::vector<viewer::RaceViewerFrame> &frames);

enum class LocalPlayedPairState { Ready, NeedComparison, NotSettled, AmbiguousCourse, MissingPickup, UnreliableClock };
struct LocalPlayedCheckpointPair {
    LocalPlayedPairState status=LocalPlayedPairState::NotSettled;
    QString mapKey, comparisonName;
    ReplayEventIdentity historyRun, comparisonRun;
    quint64 historyPreviewSerial=0, comparisonSerial=0;
    quint32 checkpointSlot=0;
    std::optional<qint64> historyPickupMs, comparisonPickupMs;
    bool operator==(const LocalPlayedCheckpointPair &) const;
};

enum class LocalCheckpointComparisonReference { Unspecified, LoadedComparisonCar };

// Created by an actual native UI/typed command scope, not by indexing a
// latest row. historyKey + version are the explicit native History selection.
struct LocalCheckpointComparisonSelection {
    QString historyKey;
    quint64 historySelectionVersion=0;
    LocalCheckpointComparisonReference reference=LocalCheckpointComparisonReference::Unspecified;
};

struct LocalCheckpointComparisonPin {
    LocalCheckpointComparisonSelection selection;
    LocalResultRef result;
    LocalResultContext scope;
    LocalPlayedCheckpointPair played;
    bool operator==(const LocalCheckpointComparisonPin &) const;
};
enum class LocalCheckpointComparisonStatus {
    Ready, ClarifyHistory, ClarifyReference, AmbiguousCourse, Unavailable, Stale
};
struct LocalCheckpointComparisonReply {
    LocalCheckpointComparisonStatus status=LocalCheckpointComparisonStatus::Unavailable;
    QString message;
    std::optional<LocalCheckpointComparisonPin> bound;
    // Signed race clock, comparison minus result: positive = result ahead.
    std::optional<qint64> deltaMs;
};

// Owner-thread only. Reads the already-selected local record and already-
// played frames of the History preview and explicit native Comparison car.
// No input/access to paths, simulated jobs, cursor, selection or edits.
LocalCheckpointComparisonReply InspectLocalCheckpointComparison(
    const TabManager &, const LocalCheckpointComparisonSelection &,
    const LocalCheckpointComparisonPin *pinned=nullptr);

} // namespace forevertas::app
#endif
