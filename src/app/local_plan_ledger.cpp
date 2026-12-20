#include "app/local_plan_ledger.h"

#include <limits>

namespace forevertas::app {
namespace {
bool Token(const QByteArray &token) { return token.size() == 32; }
LocalPlanTab NextSetup(LocalPlanTab tab, const QByteArray &token) {
    ++tab.setupRevision;
    tab.setupToken = token;
    return tab;
}
bool CanBump(const LocalPlanTab &tab, quint64 n = 1) {
    return tab.setupRevision <= std::numeric_limits<quint64>::max() - n;
}
bool AllowedCopyReference(const ReplayEventReference &r) {
    using K = ReplayEventKind;
    return ((r.kind == K::Only || r.kind == K::First || r.kind == K::Last) && r.number == 0) ||
           ((r.kind == K::Number || r.kind == K::Ordinal) && r.number > 0);
}
} // namespace

bool LocalPlanTab::valid() const {
    return lease && !tabId.isEmpty() && !tasId.isEmpty() && !mapKey.isEmpty() && baseRevision >= 0 && Token(setupToken);
}
bool LocalPlanTab::operator==(const LocalPlanTab &o) const {
    return lease == o.lease && tabId == o.tabId && tasId == o.tasId && mapKey == o.mapKey &&
           baseRevision == o.baseRevision && setupRevision == o.setupRevision &&
           searchSerial == o.searchSerial && setupToken == o.setupToken;
}
bool LocalPlanReplayPin::valid() const {
    if (identity.runId.isEmpty() || !identity.loadSerial || !identity.runRevision) return false;
    switch (role) {
    case LocalPlanReplayRole::NativeSelected: return !previewSerial && inputToken.isEmpty();
    case LocalPlanReplayRole::SettledInputPreview: return previewSerial && Token(inputToken);
    case LocalPlanReplayRole::CompletedHistory: return !previewSerial && Token(inputToken);
    }
    return false;
}
bool LocalPlanReplayPin::operator==(const LocalPlanReplayPin &o) const {
    return role == o.role && identity == o.identity && previewSerial == o.previewSerial && inputToken == o.inputToken;
}
bool LocalPlanObservation::hasReplay() const {
    return allowed && tab.valid() && pin.valid() && pin.identity == replay.identity &&
           replay.tickMs > 0 && replay.currentMs >= 0 && replay.currentMs <= replay.durationMs;
}
bool LocalPlanHistoryPin::valid() const {
    return selectionVersion && result.provenance == LocalResultProvenance::SavedCompleted &&
           Token(result.sessionToken) && Token(result.rowToken) && Token(inputToken);
}
bool LocalPlanHistoryPin::operator==(const LocalPlanHistoryPin &o) const {
    return selectionVersion == o.selectionVersion && inputToken == o.inputToken &&
           result.provenance == o.result.provenance && result.sessionToken == o.result.sessionToken &&
           result.restart == o.result.restart && result.rowToken == o.result.rowToken;
}
bool LocalPlanLedger::Binding::matches(const LocalPlanObservation &live) const {
    return live.hasReplay() && tab == live.tab && replay == live.pin;
}

std::optional<LocalPlanLedger> LocalPlanLedger::WindowThenSeek(const LocalPlanObservation &origin,
        const LocalPassWindowPlan &plan, const QByteArray &expectedSetup, bool eligiblePasses, bool readBack) {
    if (!origin.hasReplay() || !eligiblePasses || !Token(expectedSetup) ||
        (expectedSetup != origin.tab.setupToken && !CanBump(origin.tab, 2))) return {};
    auto clocks = BindLocalPassWindowRange(plan, origin.replay);
    if (!LocalWindowDestination(plan, clocks)) return {};
    LocalPlanLedger result(origin, expectedSetup == origin.tab.setupToken ? LocalPlanStage::Seek
                                                                         : LocalPlanStage::EditWindows);
    result.window_ = plan;
    result.clocks_ = std::move(clocks);
    result.expectedSetup_ = expectedSetup;
    result.readBack_ = readBack;
    return result;
}
std::optional<LocalPlanLedger> LocalPlanLedger::CopyThenSeek(const LocalPlanObservation &origin,
        const LocalPlanHistoryPin &history, const ReplayEventReference &reference, bool readBack) {
    if (!origin.hasReplay() || !history.valid() || !AllowedCopyReference(reference) ||
        reference.offsetMs % origin.replay.tickMs) return {};
    LocalPlanLedger result(origin, LocalPlanStage::OpenCopy);
    result.history_ = history;
    result.copyReference_ = reference;
    result.readBack_ = readBack;
    return result;
}
std::optional<LocalPlanLedger> LocalPlanLedger::SeekThenPlay(const LocalPlanObservation &origin,
                                                            const ReplayEventResolution &alreadyBound) {
    if (!origin.hasReplay()) return {};
    auto event = RevalidateReplayEvent(alreadyBound, origin.replay);
    if (event.status != ReplayEventStatus::Ambiguous &&
        (!event.timeMs || *event.timeMs >= origin.replay.durationMs)) return {};
    LocalPlanLedger result(origin, event.timeMs ? LocalPlanStage::Seek : LocalPlanStage::ChoosePickup);
    result.event_ = std::move(event);
    result.playAfterSeek_ = true;
    return result;
}
std::optional<LocalPlanLedger> LocalPlanLedger::Compare(const LocalPlanObservation &left, const ReplayEventReference &a,
        const LocalPlanObservation &right, const ReplayEventReference &b) {
    if (!left.hasReplay() || !right.hasReplay() || left.tab.lease != right.tab.lease ||
        left.tab.mapKey != right.tab.mapKey || left.replay.tickMs != right.replay.tickMs) return {};
    auto one = ResolveReplayEvent(a, left.replay);
    auto two = ResolveReplayEvent(b, right.replay);
    if (!one.timeMs || !two.timeMs) return {};
    LocalPlanLedger result(left, LocalPlanStage::Compare);
    result.other_ = Binding{right.tab, right.pin};
    result.event_ = std::move(one);
    result.secondEvent_ = std::move(two);
    return result;
}

LocalPlanOutcome LocalPlanLedger::outcome() const {
    auto result = outcome_;
    result.awaitingNativeReceipt = pending_ != Pending::None;
    return result;
}
bool LocalPlanLedger::fail(LocalPlanIssue issue) {
    if (outcome_.stage != LocalPlanStage::Failed) outcome_.issue = issue;
    outcome_.stage = LocalPlanStage::Failed;
    return false;
}
std::optional<qint64> LocalPlanLedger::windowStart() const {
    return clocks_ ? std::optional<qint64>(clocks_->from) : std::nullopt;
}
std::optional<qint64> LocalPlanLedger::windowEnd() const {
    return clocks_ ? std::optional<qint64>(clocks_->to) : std::nullopt;
}
bool LocalPlanLedger::acceptsWindowClock(const LocalPlanObservation &live) const {
    return window_ && clocks_ &&
           BindLocalPassWindowRange(*window_, live.replay, &*clocks_).status == LocalPassWindowStatus::Ready;
}
bool LocalPlanLedger::canEditWindows(const LocalPlanObservation &before) const {
    return pending_ == Pending::None && outcome_.stage == LocalPlanStage::EditWindows &&
           original_.matches(before) && acceptsWindowClock(before);
}
bool LocalPlanLedger::admitWindowWrite(const LocalPlanObservation &before) {
    if (!canEditWindows(before)) return false;
    pending_ = Pending::Window;
    return true;
}
bool LocalPlanLedger::recordWindowWrite(const LocalPlanObservation &after, LocalPlanNativeAck ack) {
    if (pending_ != Pending::Window) return false;
    pending_ = Pending::None;
    if (ack == LocalPlanNativeAck::None) return fail(LocalPlanIssue::Stale);
    active_.tab = NextSetup(original_.tab, expectedSetup_);
    if (ack != LocalPlanNativeAck::Applied || !after.allowed || active_.tab != after.tab) {
        outcome_.windowsEdited = LocalPlanEffect::Unverified;
        return fail(LocalPlanIssue::Unverified);
    }
    outcome_.windowsEdited = LocalPlanEffect::Verified;
    if (!active_.matches(after) || !acceptsWindowClock(after)) return fail(LocalPlanIssue::Stale);
    if (outcome_.stage != LocalPlanStage::Failed) outcome_.stage = LocalPlanStage::Seek;
    return true;
}
bool LocalPlanLedger::canOpenCopy(const LocalPlanObservation &before, const LocalPlanHistoryPin &history) const {
    return pending_ == Pending::None && outcome_.stage == LocalPlanStage::OpenCopy &&
           original_.matches(before) && history_ && *history_ == history;
}
bool LocalPlanLedger::admitCopy(const LocalPlanObservation &before, const LocalPlanHistoryPin &history) {
    if (!canOpenCopy(before, history)) return false;
    pending_ = Pending::Copy;
    return true;
}
bool LocalPlanLedger::recordCopy(const LocalPlanCreatedCopy &copy) {
    if (pending_ != Pending::Copy || !history_) return false;
    pending_ = Pending::None;
    const auto &target = copy.destination;
    const auto &source = original_.tab;
    if (!(*history_ == copy.source) || !target.valid() || target.lease != source.lease ||
        target.tabId == source.tabId || target.tasId == source.tasId ||
        target.mapKey != source.mapKey || target.searchSerial != 0) {
        outcome_.copyOpened = LocalPlanEffect::Unverified;
        return fail(LocalPlanIssue::Unverified);
    }
    destination_ = target;
    outcome_.copyOpened = LocalPlanEffect::Verified;
    if (outcome_.stage != LocalPlanStage::Failed) outcome_.stage = LocalPlanStage::AwaitReplay;
    return true;
}
void LocalPlanLedger::recordCopyWithoutIdentity(LocalPlanNativeAck ack) {
    if (pending_ != Pending::Copy) return;
    pending_ = Pending::None;
    if (ack == LocalPlanNativeAck::None) {
        fail(LocalPlanIssue::Stale);
    } else {
        outcome_.copyOpened = LocalPlanEffect::Unverified;
        fail(LocalPlanIssue::Unverified);
    }
}
bool LocalPlanLedger::settleCopiedReplay(const LocalPlanObservation &view) {
    if (outcome_.stage != LocalPlanStage::AwaitReplay) return false;
    if (!view.allowed || view.tab != *destination_) return fail(LocalPlanIssue::Stale);
    if (view.pin.identity.runId.isEmpty()) return false; // no certified frames yet
    if (!view.hasReplay() || view.pin.role != LocalPlanReplayRole::SettledInputPreview ||
        view.pin.inputToken != history_->inputToken)
        return fail(LocalPlanIssue::Stale);
    active_ = {view.tab, view.pin};
    event_ = ResolveReplayEvent(*copyReference_, view.replay);
    if (event_->status == ReplayEventStatus::Ambiguous) {
        outcome_.stage = LocalPlanStage::ChoosePickup;
        return true;
    }
    if (!event_->timeMs)
        return fail(event_->status == ReplayEventStatus::Missing ? LocalPlanIssue::Missing : LocalPlanIssue::Invalid);
    outcome_.stage = LocalPlanStage::Seek;
    return true;
}
bool LocalPlanLedger::choosePickup(const LocalPlanObservation &view, quint64 ordinal) {
    if (outcome_.stage != LocalPlanStage::ChoosePickup) return false;
    if (!active_.matches(view)) return fail(LocalPlanIssue::Stale);
    const auto choice = RevalidateReplayEvent(*event_, view.replay, ordinal);
    if (choice.issue == ReplayEventIssue::UnknownChoice) return false; // same small offer
    if (choice.status == ReplayEventStatus::Stale) return fail(LocalPlanIssue::Stale);
    if (!choice.timeMs || (playAfterSeek_ && *choice.timeMs >= view.replay.durationMs))
        return fail(LocalPlanIssue::Invalid);
    event_ = choice;
    outcome_.stage = LocalPlanStage::Seek;
    return true;
}
std::optional<qint64> LocalPlanLedger::seekTarget(const LocalPlanObservation &view) const {
    if (outcome_.stage != LocalPlanStage::Seek && outcome_.stage != LocalPlanStage::ReadBack) return {};
    return boundSeekTarget(view);
}
std::optional<qint64> LocalPlanLedger::boundSeekTarget(const LocalPlanObservation &view) const {
    if (!active_.matches(view)) return {};
    if (window_) return acceptsWindowClock(view) ? LocalWindowDestination(*window_, *clocks_) : std::nullopt;
    const auto target = event_ ? RevalidateReplayEvent(*event_, view.replay).timeMs : std::nullopt;
    if (playAfterSeek_ && target && *target >= view.replay.durationMs) return {};
    return target;
}
std::optional<qint64> LocalPlanLedger::admitSeek(const LocalPlanObservation &before) {
    if (outcome_.stage != LocalPlanStage::Seek || pending_ != Pending::None) return {};
    admittedSeek_ = boundSeekTarget(before);
    if (admittedSeek_) {
        pending_ = Pending::Seek;
        if (playAfterSeek_) priorPlayback_ = LocalPlanPlaybackRestore{before.replay.currentMs, before.playing};
    }
    return admittedSeek_;
}
bool LocalPlanLedger::recordSeek(const LocalPlanObservation &after, LocalPlanNativeAck ack) {
    if (pending_ != Pending::Seek) return false;
    pending_ = Pending::None;
    const auto expected = std::exchange(admittedSeek_, std::nullopt);
    const auto target = boundSeekTarget(after);
    if (ack == LocalPlanNativeAck::None) return fail(LocalPlanIssue::Stale);
    if (ack != LocalPlanNativeAck::Applied || !target || target != expected ||
        after.replay.currentMs != *target || (playAfterSeek_ && after.playing)) {
        outcome_.seek = LocalPlanEffect::Unverified;
        return fail(LocalPlanIssue::Unverified);
    }
    outcome_.seek = LocalPlanEffect::Verified;
    if (outcome_.stage != LocalPlanStage::Failed)
        outcome_.stage = playAfterSeek_ ? LocalPlanStage::Play :
                         readBack_ ? LocalPlanStage::ReadBack : LocalPlanStage::Done;
    return true;
}
bool LocalPlanLedger::admitPlay(const LocalPlanObservation &before) {
    if (outcome_.stage != LocalPlanStage::Play || pending_ != Pending::None || before.playing) return false;
    const auto target = boundSeekTarget(before);
    if (!target || before.replay.currentMs != *target) return false;
    admittedPlay_ = target;
    pending_ = Pending::Play;
    return true;
}
bool LocalPlanLedger::recordPlay(const LocalPlanObservation &after, LocalPlanNativeAck ack) {
    if (pending_ != Pending::Play) return false;
    pending_ = Pending::None;
    const auto expected = std::exchange(admittedPlay_, std::nullopt);
    const auto target = boundSeekTarget(after);
    if (ack == LocalPlanNativeAck::None) return fail(LocalPlanIssue::Stale);
    if (ack != LocalPlanNativeAck::Applied || !target || expected != target ||
        !after.playing || after.replay.currentMs != *target) {
        outcome_.playbackStarted = LocalPlanEffect::Unverified;
        return fail(LocalPlanIssue::Unverified);
    }
    outcome_.playbackStarted = LocalPlanEffect::Verified;
    if (outcome_.stage != LocalPlanStage::Failed) outcome_.stage = LocalPlanStage::Done;
    return true;
}
std::optional<LocalPlanPlaybackRestore> LocalPlanLedger::admitSeekRestore(const LocalPlanObservation &before) {
    if (!playAfterSeek_ || pending_ != Pending::None || outcome_.stage != LocalPlanStage::Failed ||
        outcome_.seek != LocalPlanEffect::Verified || outcome_.playbackStarted != LocalPlanEffect::None ||
        !priorPlayback_ || before.playing) return {};
    const auto target = boundSeekTarget(before);
    if (!target || *target != before.replay.currentMs ||
        (priorPlayback_->playing && priorPlayback_->timeMs >= before.replay.durationMs)) return {};
    pending_ = Pending::RestoreSeek;
    return priorPlayback_;
}
bool LocalPlanLedger::recordSeekRestore(const LocalPlanObservation &after, LocalPlanNativeAck ack) {
    if (pending_ != Pending::RestoreSeek) return false;
    pending_ = Pending::None;
    if (ack == LocalPlanNativeAck::None) return false;
    if (ack != LocalPlanNativeAck::Applied || !active_.matches(after) ||
        priorPlayback_->timeMs != after.replay.currentMs || priorPlayback_->playing != after.playing) {
        outcome_.seek = LocalPlanEffect::Unverified;
        return false;
    }
    outcome_.seek = LocalPlanEffect::Restored;
    return true;
}

bool LocalPlanLedger::verifyReadBack(const LocalPlanObservation &view) {
    if (outcome_.stage != LocalPlanStage::ReadBack) return false;
    const auto target = seekTarget(view);
    if (!target || *target != view.replay.currentMs) return fail(LocalPlanIssue::Stale);
    outcome_.readVerified = true;
    outcome_.stage = LocalPlanStage::Done;
    return true;
}
std::optional<std::pair<qint64, qint64>> LocalPlanLedger::comparisonTargets(
        const LocalPlanObservation &left, const LocalPlanObservation &right) const {
    if (outcome_.stage != LocalPlanStage::Compare || !original_.matches(left) || !other_->matches(right)) return {};
    const auto a = RevalidateReplayEvent(*event_, left.replay);
    const auto b = RevalidateReplayEvent(*secondEvent_, right.replay);
    if (!a.timeMs || !b.timeMs) return {};
    return std::pair<qint64, qint64>{*a.timeMs, *b.timeMs};
}
bool LocalPlanLedger::verifyComparison(const LocalPlanObservation &left, const LocalPlanObservation &right,
                                       std::pair<qint64, qint64> sampled) {
    if (outcome_.stage != LocalPlanStage::Compare) return false;
    const auto targets = comparisonTargets(left, right);
    if (!targets) return fail(LocalPlanIssue::Stale);
    if (*targets != sampled) return fail(LocalPlanIssue::Unverified);
    outcome_.readVerified = true;
    outcome_.stage = LocalPlanStage::Done;
    return true;
}
void LocalPlanLedger::abandon(LocalPlanIssue reason) {
    if (reason != LocalPlanIssue::None && outcome_.stage != LocalPlanStage::Done && outcome_.stage != LocalPlanStage::Failed)
        fail(reason);
}
bool LocalPlanLedger::canRestoreWindows(const LocalPlanObservation &view) const {
    return pending_ == Pending::None && outcome_.stage == LocalPlanStage::Failed &&
           outcome_.windowsEdited == LocalPlanEffect::Verified && outcome_.seek != LocalPlanEffect::Verified && view.allowed && view.tab == active_.tab && CanBump(view.tab);
}
bool LocalPlanLedger::admitWindowRestore(const LocalPlanObservation &before) {
    if (!canRestoreWindows(before)) return false;
    pending_ = Pending::Restore;
    return true;
}
bool LocalPlanLedger::recordWindowRestore(const LocalPlanObservation &after, LocalPlanNativeAck ack) {
    if (pending_ != Pending::Restore) return false;
    pending_ = Pending::None;
    if (ack == LocalPlanNativeAck::None) return false; // original write still stands
    if (ack != LocalPlanNativeAck::Applied || !after.allowed ||
        after.tab != NextSetup(active_.tab, original_.tab.setupToken)) {
        outcome_.windowsEdited = LocalPlanEffect::Unverified;
        return false;
    }
    outcome_.windowsEdited = LocalPlanEffect::Restored;
    return true;
}

} // namespace forevertas::app
