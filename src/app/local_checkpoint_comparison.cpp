#include "app/local_checkpoint_comparison.h"

#include "app/history_model.h"
#include "app/tab_manager.h"
#include "app/tab_session.h"
#include "viewer/race_viewer_controller.h"

#include <QCryptographicHash>
#include <QThread>

namespace forevertas::app {
namespace {
using Status=LocalCheckpointComparisonStatus;

LocalCheckpointComparisonReply Fail(Status status,const QString &message) {
    return {status,message,std::nullopt,std::nullopt};
}
LocalPickupClock InvalidClock() { return {LocalPickupClockState::Unreliable,std::nullopt}; }
}

LocalPickupClock ReadObservedSingleCheckpoint(const std::vector<viewer::RaceViewerFrame> &frames) {
    // Refuse the count-only placeholder that BuildCheckpointSplits would
    // expand for missed/multiple pickups. Require adjacent observed ticks
    // from the canonical race zero, a single-lap route and one checkpoint.
    if (frames.empty()) return {};
    constexpr qint64 maxFirstPickupMs=120000;
    const auto &start=frames.front();
    if (start.timeMs!=0 || start.checkpointsCollected!=0 || start.checkpointsTotal!=1 ||
        start.totalLaps!=1 || start.completedLaps!=0 || start.raceCompleted) return InvalidClock();
    qint64 previous=0;
    for (std::size_t i=1;i<frames.size();++i) {
        const auto &frame=frames[i];
        if (previous>=maxFirstPickupMs) return {};
        if (frame.timeMs!=previous+10 || frame.checkpointsTotal!=1 ||
            frame.totalLaps!=1 || frame.completedLaps>1 || frame.checkpointsCollected>1) return InvalidClock();
        // No slot-level event provenance is available on these frames.
        // Do not call a count change on the finish tick a separate pickup.
        if (frame.raceCompleted)
            return frame.checkpointsCollected ? InvalidClock() : LocalPickupClock{};
        if (frame.completedLaps!=0) return InvalidClock();
        if (frame.checkpointsCollected==1) return {LocalPickupClockState::Observed,frame.timeMs};
        previous=frame.timeMs;
    }
    return {};
}

bool LocalPlayedCheckpointPair::operator==(const LocalPlayedCheckpointPair &o) const {
    return status==o.status && mapKey==o.mapKey && comparisonName==o.comparisonName &&
           historyRun==o.historyRun && comparisonRun==o.comparisonRun &&
           historyPreviewSerial==o.historyPreviewSerial && comparisonSerial==o.comparisonSerial &&
           checkpointSlot==o.checkpointSlot && historyPickupMs==o.historyPickupMs &&
           comparisonPickupMs==o.comparisonPickupMs;
}

bool LocalCheckpointComparisonPin::operator==(const LocalCheckpointComparisonPin &o) const {
    return selection.historyKey==o.selection.historyKey &&
           selection.historySelectionVersion==o.selection.historySelectionVersion &&
           selection.reference==o.selection.reference && result==o.result && scope==o.scope && played==o.played;
}

LocalCheckpointComparisonReply InspectLocalCheckpointComparison(
    const TabManager &tabs,const LocalCheckpointComparisonSelection &selection,
    const LocalCheckpointComparisonPin *pinned) {
    auto fail=[pinned](Status status,const QString &message) {
        return pinned ? Fail(Status::Stale,QStringLiteral("The History result or reference changed. Ask again."))
                      : Fail(status,message);
    };
    if (QThread::currentThread()!=tabs.thread())
        return Fail(Status::Unavailable,QStringLiteral("The local run view is busy."));
    if (selection.historyKey.isEmpty() || !selection.historySelectionVersion)
        return fail(Status::ClarifyHistory,QStringLiteral("Which result? Select a completed local row in History."));
    if (selection.reference!=LocalCheckpointComparisonReference::LoadedComparisonCar)
        return fail(Status::ClarifyReference,QStringLiteral("Compare with the loaded Comparison car?"));
    const auto *const tab=tabs.current();
    const auto *const history=tabs.history();
    if (!tab || !history || !tab->controller() || !tab->viewer() || !tab->tas() || !tab->setup())
        return fail(Status::Unavailable,QStringLiteral("No local run is open."));
    const auto &search=*tab->controller();
    const auto &viewer=*tab->viewer();
    const auto map=tab->tas()->mapKey();
    if (map.isEmpty() || history->mapKey()!=map || viewer.loadedMapKey()!=map ||
        search.running() || search.stopping() || search.evaluatingBase() || search.extractingReplayInputs())
        return fail(Status::Unavailable,QStringLiteral("Wait for this local run and History view to settle."));
    const auto row=history->get(history->indexOfKey(selection.historyKey));
    const auto directory=row.value(QStringLiteral("session")).toString();
    const auto record=row.value(QStringLiteral("record")).toMap();
    bool validRestart=false;
    const auto restart=row.value(QStringLiteral("restart")).toLongLong(&validRestart);
    if (row.value(QStringLiteral("key")).toString()!=selection.historyKey ||
        !row.value(QStringLiteral("local")).toBool() || row.value(QStringLiteral("running")).toBool() ||
        row.value(QStringLiteral("aborted")).toBool() || row.value(QStringLiteral("tasId")).toString()!=tab->tas()->id() ||
        !validRestart || restart<0 || directory.isEmpty() || directory!=search.selectedSessionDirectory() ||
        restart!=search.selectedCycleRestart() || record.isEmpty())
        return fail(Status::ClarifyHistory,QStringLiteral("Select that completed local result in History."));
    QVariantMap session;
    const auto sessions=search.sessionOptions();
    if (sessions.size()>2048) return fail(Status::Unavailable,QStringLiteral("The selected History source is unavailable."));
    for (const auto &entry:sessions) {
        const auto s=entry.toMap();
        if (s.value(QStringLiteral("directory")).toString()!=directory) continue;
        if (!session.isEmpty()) return fail(Status::Unavailable,QStringLiteral("The selected History source is ambiguous."));
        session=s;
    }
    if (session.isEmpty() || session.value(QStringLiteral("mapKey")).toString()!=map ||
        session.value(QStringLiteral("tasId")).toString()!=tab->tas()->id() ||
        session.value(QStringLiteral("backend")).toString()!=QLatin1String("optimized-cpu") ||
        session.value(QStringLiteral("approximate")).toBool() ||
        session.value(QStringLiteral("replayPath")).toString()!=search.replayPath())
        return fail(Status::Unavailable,QStringLiteral("The selected result lacks an exact local replay source."));
    const auto inputs=search.selectedInputsText();
    if (inputs.isEmpty() || inputs.size()>1024*1024)
        return fail(Status::Unavailable,QStringLiteral("The selected History inputs are not loaded."));

    LocalResultContext scope;
    scope.tabId=tab->id(); scope.tasId=tab->tas()->id(); scope.mapKey=map; scope.runId=viewer.selectedRunId();
    scope.setupRevision=tab->setup()->revision(); scope.searchSerial=search.searchSerial(); scope.baseRevision=tab->tas()->baseRevision();
    scope.historySessionToken=QCryptographicHash::hash(directory.toUtf8(),QCryptographicHash::Sha256);
    scope.historyOwner={scope.tasId,map,row.value(QStringLiteral("tabId")).toString(),{}};
    const auto cached=ReadLocalCachedResults(scope,{},QVariantList{record},restart,false,false);
    LocalResultRequest query;
    query.scope=LocalResultScopeKind::SelectedHistory; query.selection=LocalResultSelection::SelectedCompleted;
    const auto result=DiscoverLocalResult(cached,query);
    if (result.status!=LocalResultStatus::Ok || !result.result || result.result->approximateComparison ||
        !result.result->savedInputDeclared || !result.result->observedSaveUtcMs ||
        !result.result->attempts || !*result.result->attempts)
        return fail(Status::Unavailable,QStringLiteral("That exact completed local result is not available."));

    const auto pair=viewer.localPlayedCheckpointPair(inputs);
    using Pair=LocalPlayedPairState;
    if (pair.status==Pair::NeedComparison)
        return fail(Status::ClarifyReference,QStringLiteral("Add the desired Comparison car on this map first."));
    if (pair.status==Pair::AmbiguousCourse)
        return fail(Status::AmbiguousCourse,QStringLiteral("I can't match a physical checkpoint across these runs."));
    if (pair.status==Pair::MissingPickup)
        return fail(Status::Unavailable,QStringLiteral("Both loaded runs need an observed checkpoint pickup."));
    if (pair.status!=Pair::Ready || pair.mapKey!=map || !pair.historyPickupMs || !pair.comparisonPickupMs)
        return fail(Status::Unavailable,QStringLiteral("The selected result's exact preview isn't ready for comparison."));
    LocalCheckpointComparisonPin current{selection,result.result->identity,scope,pair};
    if (pinned && !(current==*pinned)) return fail(Status::Stale,QString());
    const qint64 delta=*pair.comparisonPickupMs-*pair.historyPickupMs;
    const auto summary=delta==0 ? QStringLiteral("Same first pickup time")
                                : QStringLiteral("%1 ms %2").arg(delta>0?delta:-delta)
                                      .arg(delta>0?QStringLiteral("ahead"):QStringLiteral("behind"));
    return {Status::Ready,QStringLiteral("History preview vs. %1: %2 at the first checkpoint (%3 ms vs. %4 ms).")
                          .arg(pair.comparisonName,summary)
                          .arg(*pair.historyPickupMs).arg(*pair.comparisonPickupMs),
            std::move(current),delta};
}
} // namespace forevertas::app
