#ifndef FOREVERTAS_APP_LOCAL_RESULT_DISCOVERY_H
#define FOREVERTAS_APP_LOCAL_RESULT_DISCOVERY_H

#include <QByteArray>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtTypes>

#include <optional>
#include <vector>

namespace forevertas::app {

class TabManager;

enum class LocalResultScopeKind { CurrentJob, SelectedHistory };
enum class LocalResultSelection { CurrentRetained, SelectedCompleted, LatestCompleted, BestDisplayedPrimary };
enum class LocalResultStatus { Ok, Missing, Ambiguous, Incomplete, Stale, Invalid, Unavailable };
enum class LocalResultProvenance { NativeRetained, SavedCompleted };
enum class LocalResultDirection { Higher, Lower, Unordered };
enum class LocalResultWinner { Baseline, Mutation };

struct LocalResultOwnerTag {
    QString tasId, mapKey, tabId;
    std::optional<quint64> searchSerial;
    bool operator==(const LocalResultOwnerTag &other) const;
};

struct LocalResultContext {
    QString tabId, tasId, mapKey, runId;
    quint64 setupRevision=0, searchSerial=0;
    int baseRevision=0;
    // Internal fingerprints of native session identities, never local file
    // names or paths and never authorization to open a file or select a row.
    QByteArray currentJobToken, historySessionToken;
    bool running=false, stopping=false;
    // From the matching cached native session, never guessed from the
    // currently open TAS or substituted after switching tabs.
    LocalResultOwnerTag currentOwner, historyOwner;
    bool operator==(const LocalResultContext &other) const;
};

struct LocalResultPrimary {
    QString label, kind, unit;
    double displayValue=0.; // Native units for kind, not necessarily sort key.
    double comparisonValue=0.;
    std::optional<int> objectiveIndex;
    QByteArray columnContract; // Opaque hash of native declared columns, including private objective labels.
    LocalResultDirection direction=LocalResultDirection::Unordered;
    bool compareValid=false;
};

struct LocalResultRef {
    LocalResultProvenance provenance=LocalResultProvenance::NativeRetained;
    QByteArray sessionToken;
    quint64 restart=0;
    QByteArray rowToken; // Identifies observed result metadata, never input bytes.
    bool operator==(const LocalResultRef &other) const;
};

struct LocalDiscoveredResult {
    LocalResultRef identity;
    QString targetId;
    LocalResultPrimary primary;
    std::optional<quint64> attempts, reportedImprovements;
    std::optional<int> searchedBaseRevision;
    std::optional<qint64> observedSaveUtcMs; // No durable save time for the live row.
    bool fromOlderBase=false;
    bool live=false, approximateComparison=false;
    bool savedInputDeclared=false; // Metadata only; not a file existence check.
    std::optional<LocalResultWinner> nativeWinner; // Present only in the live cache, not saved History.
};

struct LocalResultSnapshot {
    LocalResultContext context;
    std::optional<LocalDiscoveredResult> retained;
    std::vector<LocalDiscoveredResult> completed;
    std::optional<quint64> selectedCycleRestart;
    bool historyHasNewer=false, historyHasOlder=false, historyTruncated=false;
    bool retainedOwnerUnknown=false, historyOwnerUnknown=false, retainedIncomplete=false;
};

struct LocalResultRequest {
    // No implicit switch across active job and a browsed history session.
    LocalResultScopeKind scope=LocalResultScopeKind::CurrentJob;
    LocalResultSelection selection=LocalResultSelection::CurrentRetained;
    bool viewedPageOnly=false;  // User explicitly asked for this page.
    std::optional<int> historyBaseRevision;
    std::optional<LocalResultContext> expected;
    std::optional<LocalResultRef> exactResult;
};

struct LocalResultReply {
    LocalResultStatus status=LocalResultStatus::Unavailable;
    LocalResultContext context;
    QString message;
    std::optional<LocalDiscoveredResult> result;
    std::vector<LocalDiscoveredResult> choices;
    qsizetype choiceCount=0;
};

// Typed adaptation of the same already-cached native rows presented by
// SearchController / ResultTable. Does not read the filesystem or simulate.
LocalResultSnapshot ReadLocalCachedResults(
    const LocalResultContext &, const QVariantMap &liveRow,
    const QVariantList &historyRows, qint64 selectedCycleRestart,
    bool hasOlder, bool hasNewer);
std::optional<LocalResultSnapshot> ReadActiveLocalResults(const TabManager &);
// Only the selected tab's current-job cache. Does not inspect the selected
// History page, its loaded input script, or any result file.
std::optional<LocalResultSnapshot> ReadActiveLocalCurrentResult(const TabManager &);

// No actions, scripts, private paths, selection or writes.
LocalResultReply DiscoverLocalResult(const LocalResultSnapshot &,
                                    const LocalResultRequest &);

} // namespace forevertas::app
#endif
