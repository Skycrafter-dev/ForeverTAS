#include "app/local_plan_ledger.h"

#include <iostream>
#include <limits>
#include <stdexcept>

using namespace forevertas::app;
namespace {
using S = LocalPlanStage;
using I = LocalPlanIssue;
using F = LocalPlanEffect;
using K = ReplayEventKind;
using A = LocalPlanNativeAck;
int checks = 0;
void Check(bool ok, const char *why) {
    ++checks;
    if (!ok) throw std::runtime_error(why);
}
QByteArray Hash(char identity) { return QByteArray(32, identity); }

LocalPlanObservation A12() {
    // Measured on the stock guided replay: pickup tick 638, recorded
    // Finish 19.099 s, last seekable frame 19.090 s. IDs here are fixtures.
    const ReplayEventIdentity run{"preview", 2, 4};
    return {{12,"source-tab","source-tas","A12-Speed",3,10,8,Hash('s')},
            {LocalPlanReplayRole::SettledInputPreview,run,5,Hash('a')},
            {run,80,19090,10,{{1,6380,false}, {0,19099,true,true}}},true};
}
LocalPassWindowPlan Window(bool startRelative = false) {
    LocalPassWindowPlan plan;
    plan.navigation = LocalWindowNavigation::End;
    if (startRelative) {
        plan.startEvent = ReplayEventReference{K::Next,0,-500};
        plan.endAtStartEvent = true;
    } else {
        plan.startMs = 500;
        plan.endEvent = ReplayEventReference{K::Next};
    }
    return plan;
}
LocalPlanObservation Edited(LocalPlanObservation before) {
    ++before.tab.setupRevision;
    before.tab.setupToken = Hash('e');
    return before;
}
LocalPlanHistoryPin Selected() {
    return {{LocalResultProvenance::SavedCompleted,Hash('h'),2,Hash('r')},Hash('b'),3};
}
LocalPlanObservation CopyFrom(const LocalPlanObservation &source) {
    auto copy = source;
    copy.tab = {source.tab.lease,"new-tab","new-TAS",source.tab.mapKey,0,1,0,Hash('c')};
    copy.pin = {LocalPlanReplayRole::SettledInputPreview,{"preview",1,1},6,Selected().inputToken};
    copy.replay.identity = copy.pin.identity;
    copy.replay.currentMs = 0;
    return copy;
}

void WindowReadBack() {
    const auto source = A12();
    auto work = LocalPlanLedger::WindowThenSeek(source,Window(),Hash('e'),true,true);
    Check(work && work->outcome().stage == S::EditWindows && work->windowStart() == 500 &&
          work->windowEnd() == 6380, "A12 native range did not bind");
    Check(!work->admitSeek(source) && !work->verifyReadBack(source) &&
          !work->recordWindowWrite(Edited(source),A::Applied), "a dependency was forged without admission");
    auto changed = source;
    ++changed.tab.setupRevision; // identical setup values, but manual edit/revert
    Check(!work->admitWindowWrite(changed), "stale setup epoch admitted");
    changed = source; ++changed.tab.searchSerial;
    Check(!work->admitWindowWrite(changed), "a new search inherited an edit");
    changed = source; ++changed.pin.previewSerial;
    Check(!work->admitWindowWrite(changed), "same run ID and geometry, different preview build");
    changed = source; changed.replay.currentMs = 6381;
    Check(work->admitWindowWrite(changed) && !work->admitWindowWrite(changed), "double native admission");
    auto actual = Edited(changed);
    Check(work->recordWindowWrite(actual,A::Applied) && work->outcome().windowsEdited == F::Verified &&
          !work->recordWindowWrite(actual,A::Applied), "verified setup revision/row token");
    Check(!work->admitSeek(source) && work->admitSeek(actual) == 6380 && !work->admitSeek(actual),
          "wrong phase/old scope sought, or frozen event was reselected after playhead moved");
    actual.replay.currentMs = 6380;
    Check(work->recordSeek(actual,A::Applied) && work->outcome().stage == S::ReadBack &&
          work->verifyReadBack(actual) && work->outcome().stage == S::Done &&
          work->outcome().seek == F::Verified && work->outcome().readVerified, "actual readback dependency");
    work->cancel();
    Check(work->outcome().stage == S::Done && !work->canRestoreWindows(actual), "late cancel rewound committed work");

    auto noOp = LocalPlanLedger::WindowThenSeek(source,Window(true),source.tab.setupToken,true);
    Check(noOp && noOp->windowStart() == 5880 && noOp->windowEnd() == 6380 &&
          noOp->admitSeek(source) == 6380, "‘that checkpoint’ ought to refer to the un-offset occurrence");
    auto landed = source;
    landed.replay.currentMs = 6380;
    Check(noOp->recordSeek(landed,A::Applied) && noOp->outcome().windowsEdited == F::None, "no-op made a setup edit");
    Check(!LocalPlanLedger::WindowThenSeek(source,Window(),Hash('e'),false), "no eligible passes still sought");
    auto badRange = Window(); badRange.startMs = 7000;
    Check(!LocalPlanLedger::WindowThenSeek(source,badRange,Hash('e'),true), "negative interval accepted");
    auto wrap = source; wrap.tab.setupRevision = std::numeric_limits<quint64>::max()-1;
    Check(!LocalPlanLedger::WindowThenSeek(wrap,Window(),Hash('e'),true), "no revision left for an inverse");
}

void CancelsAndWindowRestore() {
    const auto source = A12();
    const auto post = Edited(source);
    auto before = *LocalPlanLedger::WindowThenSeek(source,Window(),Hash('e'),true);
    before.cancel();
    Check(!before.admitWindowWrite(source) && before.outcome().windowsEdited == F::None, "pre-action cancellation");
    auto cancelled = *LocalPlanLedger::WindowThenSeek(source,Window(),Hash('e'),true);
    Check(cancelled.admitWindowWrite(source), "window admission");
    cancelled.cancel();   // the actual native write can be acknowledged afterwards
    Check(cancelled.outcome().awaitingNativeReceipt, "pending native work was reported as nothing changed");
    Check(cancelled.recordWindowWrite(post,A::Applied) && cancelled.outcome().windowsEdited == F::Verified &&
          cancelled.outcome().issue == I::Cancelled && !cancelled.admitSeek(post), "late write acknowledgment went into seek");

    auto newer = post;
    ++newer.tab.setupRevision;
    Check(!cancelled.admitWindowRestore(newer), "rollback overwrote a newer setup");
    newer = post; ++newer.tab.lease;
    Check(!cancelled.admitWindowRestore(newer) && cancelled.admitWindowRestore(post) &&
          !cancelled.admitWindowRestore(post), "restore ignored human ownership or duplicates");
    auto reverted = post;
    ++reverted.tab.setupRevision;
    reverted.tab.setupToken = source.tab.setupToken;
    Check(cancelled.recordWindowRestore(reverted,A::Applied) && cancelled.outcome().windowsEdited == F::Restored &&
          cancelled.outcome().stage == S::Failed, "inverse falsely said the full plan succeeded");

    auto unknown = *LocalPlanLedger::WindowThenSeek(source,Window(),Hash('e'),true);
    Check(unknown.admitWindowWrite(source), "write admission");
    newer = post; newer.tab.setupToken = Hash('x');
    Check(!unknown.recordWindowWrite(newer,A::Applied) && unknown.outcome().windowsEdited == F::Unverified &&
          !unknown.admitWindowRestore(newer), "unconfirmed write claimed no edit or authorized inverse");

    auto sameValues = *LocalPlanLedger::WindowThenSeek(source,Window(),Hash('e'),true);
    Check(sameValues.admitWindowWrite(source) && !sameValues.recordWindowWrite(post,A::Uncertain) &&
          sameValues.outcome().windowsEdited == F::Unverified && !sameValues.admitWindowRestore(post),
          "matching state alone was treated as a native write receipt");

    auto read = *LocalPlanLedger::WindowThenSeek(source,Window(),Hash('e'),true,true);
    Check(read.admitWindowWrite(source) && read.recordWindowWrite(post,A::Applied) &&
          read.admitSeek(post) == 6380, "owned window/seek chain");
    auto arrived = post;
    arrived.replay.currentMs = 6380;
    Check(read.recordSeek(arrived,A::Applied), "verified move");
    arrived.replay.currentMs = 6390;
    Check(!read.verifyReadBack(arrived) && read.outcome().seek == F::Verified &&
          read.outcome().issue == I::Stale && !read.canRestoreWindows(arrived),
          "readback drift obscured the verified prefix");
}

void CopyDependencies() {
    const auto source = A12();
    auto copy = CopyFrom(source);
    auto plan = *LocalPlanLedger::CopyThenSeek(source,Selected(),{K::First},true);
    const LocalPlanCreatedCopy receipt{Selected(),copy.tab};
    auto changed = Selected(); ++changed.selectionVersion;
    Check(!plan.admitCopy(source,changed) && !plan.recordCopy(receipt) && !plan.admitSeek(source),
          "changed explicit row or forged callback acquired a tab");
    auto switched = source; switched.tab.tabId = "other-open-tab";
    Check(!plan.admitCopy(switched,Selected()) && plan.admitCopy(source,Selected()) &&
          !plan.admitCopy(source,Selected()), "copied from a foreign tab or command twice");
    Check(plan.recordCopy(receipt) && plan.destination() == copy.tab && !plan.recordCopy(receipt) &&
          plan.outcome().copyOpened == F::Verified, "native new-tab identity was not handed forward");
    auto pending = copy; pending.pin = {}; // caller has no certified full preview
    Check(!plan.settleCopiedReplay(pending) && plan.outcome().stage == S::AwaitReplay && !plan.admitSeek(copy),
          "guess from a pending preview");
    Check(plan.settleCopiedReplay(copy) && !plan.admitSeek(source) && plan.admitSeek(copy) == 6380,
          "second clause resolved in the source");
    copy.replay.currentMs = 6380;
    Check(plan.recordSeek(copy,A::Applied) && plan.verifyReadBack(copy) &&
          plan.outcome().copyOpened == F::Verified && plan.outcome().readVerified &&
          !plan.canRestoreWindows(copy), "a successful copy was treated as a reversible setup edit");

    auto late = *LocalPlanLedger::CopyThenSeek(source,Selected(),{K::First});
    Check(late.admitCopy(source,Selected()), "copy admission");
    late.cancel();
    Check(late.recordCopy(receipt) && late.outcome().copyOpened == F::Verified && late.outcome().issue == I::Cancelled &&
          !late.settleCopiedReplay(copy) && !late.admitSeek(copy), "cancellation lost an actual newly created tab");

    auto noTab = *LocalPlanLedger::CopyThenSeek(source,Selected(),{K::First});
    Check(noTab.admitCopy(source,Selected()) && noTab.outcome().awaitingNativeReceipt, "copy witness missing");
    noTab.recordCopyWithoutIdentity(A::Uncertain);
    Check(noTab.outcome().copyOpened == F::Unverified && !noTab.outcome().awaitingNativeReceipt &&
          !noTab.destination() && !noTab.admitSeek(copy), "unknown create invented a tab");

    const auto fresh = [&] {
        auto result = *LocalPlanLedger::CopyThenSeek(source,Selected(),{K::Only});
        Check(result.admitCopy(source,Selected()) && result.recordCopy(receipt), "failed copy setup");
        return result;
    };
    auto wrong = *LocalPlanLedger::CopyThenSeek(source,Selected(),{K::First});
    Check(wrong.admitCopy(source,Selected()) && !wrong.recordCopy({Selected(),source.tab}) &&
          wrong.outcome().copyOpened == F::Unverified && !wrong.destination(), "source rebrand as a new tab");
    wrong = fresh();
    auto impostor = copy;
    impostor.pin.role = LocalPlanReplayRole::CompletedHistory;
    impostor.pin.previewSerial = 0;
    Check(!wrong.settleCopiedReplay(impostor) && wrong.outcome().copyOpened == F::Verified &&
          !wrong.admitSeek(impostor), "a History replay was mistaken for the exact copied script's settled preview");
    wrong = fresh(); impostor = copy; impostor.pin.inputToken = Hash('x');
    Check(!wrong.settleCopiedReplay(impostor) && wrong.outcome().issue == I::Stale, "wrong copied input");
    wrong = fresh(); impostor = copy; ++impostor.tab.searchSerial;
    Check(!wrong.settleCopiedReplay(impostor) && wrong.outcome().issue == I::Stale, "new job in acquired tab");
    wrong = fresh(); impostor = copy; impostor.replay.splits = {{0,19099,true,true}};
    Check(!wrong.settleCopiedReplay(impostor) && wrong.outcome().issue == I::Missing &&
          wrong.outcome().copyOpened == F::Verified, "missing pickup synthesized or hid an existing copy");
    auto departed = fresh();
    Check(!departed.settleCopiedReplay(source) && departed.outcome().copyOpened == F::Verified &&
          !departed.admitSeek(source), "human switched away but seek hopped back");

    Check(LocalPlanLedger::CopyThenSeek(source,Selected(),{K::Ordinal,2}).has_value() &&
          !LocalPlanLedger::CopyThenSeek(source,Selected(),{K::Ordinal,0}),
          "a positive fixed occurrence should bind to the copied run only");
    const auto unbounded = LocalPlanLedger::CopyThenSeek(source,Selected(),{K::Next});
    auto notSaved = Selected(); notSaved.result.provenance = LocalResultProvenance::NativeRetained;
    Check(!unbounded && !LocalPlanLedger::CopyThenSeek(source,notSaved,{K::First}),
          "arbitrary create reference or retained non-History copied");
}

void AmbiguityAndReadOnly() {
    const auto source = A12();
    auto copy = CopyFrom(source);
    copy.replay.splits.clear();
    for (int i=1;i<=9;++i) copy.replay.splits.push_back({1, 200*i, false});
    const auto picked = [&] {
        auto result = *LocalPlanLedger::CopyThenSeek(source,Selected(),{K::Number,1});
        Check(result.admitCopy(source,Selected()) && result.recordCopy({Selected(),copy.tab}) &&
              result.settleCopiedReplay(copy), "repeated pick-up setup");
        return result;
    };
    auto plan = picked();
    Check(plan.outcome().stage == S::ChoosePickup && plan.pickups()->matchCount == 9 &&
          plan.pickups()->candidates.size() == kReplayEventChoiceLimit && !plan.admitSeek(copy),
          "ambiguous occurrence was guessed");
    Check(!plan.choosePickup(copy,7) && !plan.choosePickup(copy,0) && plan.outcome().stage == S::ChoosePickup,
          "hidden or invalid occurrence accepted");
    auto drift = copy; drift.replay.currentMs = 350;
    Check(plan.choosePickup(drift,3) && plan.admitSeek(drift) == 600, "choice not bound to offered occurrence");
    drift.replay.currentMs = 600;
    Check(plan.recordSeek(drift,A::Applied) && plan.outcome().stage == S::Done, "chosen seek not verified");

    auto replaced = picked();
    auto sameLabel = copy;
    ++sameLabel.pin.previewSerial; // same logical name, different inputs preview build
    Check(!replaced.choosePickup(sameLabel,1) && replaced.outcome().issue == I::Stale &&
          replaced.outcome().copyOpened == F::Verified, "same-ID preview replacement survived clarification");

    const auto pair = [&] {
        return *LocalPlanLedger::Compare(source,{K::First},copy,{K::Last});
    };
    auto read = pair();
    const auto clocks = read.comparisonTargets(source,copy);
    Check(clocks == std::pair<qint64,qint64>{6380,1800} && !read.admitSeek(source) &&
          !read.admitCopy(source,Selected()) && !read.admitWindowWrite(source), "read-only scope gained authority");
    Check(read.verifyComparison(source,copy,*clocks) && read.outcome().readVerified &&
          read.outcome().seek == F::None && read.outcome().copyOpened == F::None, "read-only comparison");
    read = pair();
    Check(!read.verifyComparison(source,copy,{6380,1600}) && read.outcome().issue == I::Unverified &&
          !read.outcome().readVerified, "sample from a different event was certified");
    read = pair(); ++copy.tab.baseRevision;
    Check(!read.verifyComparison(source,copy,*clocks) && read.outcome().issue == I::Stale, "comparison from wrong base");
    copy.tab.mapKey = "another-map";
    Check(!LocalPlanLedger::Compare(source,{K::First},copy,{K::Last}), "cross-map comparison admitted");
}
void SeekThenPlay() {
    const auto source = A12();
    const auto bound = ResolveReplayEvent({K::Next},source.replay);
    const auto make = [&] { return *LocalPlanLedger::SeekThenPlay(source,bound); };
    auto work = make();
    auto during = source;
    during.replay.currentMs = 700;
    during.playing = true; // capture the state at actual seek admission, not utterance start
    Check(!work.admitPlay(during) && !work.recordPlay(during,A::Applied),
          "play skipped the timeline stage");
    Check(work.admitSeek(during) == 6380, "playhead advancement changed pinned seek");
    auto paused = during;
    paused.replay.currentMs = 6380;
    paused.playing = false;
    Check(work.recordSeek(paused,A::Applied) && work.outcome().stage == S::Play &&
          work.outcome().seek == F::Verified && work.outcome().playbackStarted == F::None,
          "seek didn't require an actual paused target");
    auto human = paused; human.replay.currentMs = 6400;
    Check(!work.admitPlay(human), "different cursor was played");
    human = paused; ++human.pin.previewSerial;
    Check(!work.admitPlay(human), "stale preview hit Play");
    human = paused; ++human.tab.searchSerial;
    Check(!work.admitPlay(human), "unrelated search leaked across the pair");
    Check(work.admitPlay(paused) && !work.admitPlay(paused), "play admission was not exact-once");
    auto playing = paused; playing.playing = true;
    Check(work.recordPlay(playing,A::Applied) && work.outcome().stage == S::Done &&
          work.outcome().playbackStarted == F::Verified && !work.admitSeekRestore(paused) &&
          work.outcome().windowsEdited == F::None && work.outcome().copyOpened == F::None,
          "playback proof or scope purity");

    auto finish = ResolveReplayEvent({K::Finish},source.replay);
    Check(!LocalPlanLedger::SeekThenPlay(source,finish), "native end-of-run Play would have wrapped");
    const auto justBefore = ResolveReplayEvent({K::Finish,0,-10},source.replay);
    Check(LocalPlanLedger::SeekThenPlay(source,justBefore)->admitSeek(source) == 19080,
          "the valid tick before actual Finish could not be played");

    auto twice = source;
    twice.replay.splits = {{1,800,false},{1,6300,false}};
    const auto choices = ResolveReplayEvent({K::Number,1},twice.replay);
    const auto choice = RevalidateReplayEvent(choices,twice.replay,2);
    auto chosen = LocalPlanLedger::SeekThenPlay(twice,choice);
    Check(chosen && chosen->outcome().stage == S::Seek && chosen->admitSeek(twice) == 6300,
          "an already chosen occurrence got resolved again");
    twice.replay.splits = {{1,800,false},{1,19090,false}};
    auto clarify = LocalPlanLedger::SeekThenPlay(twice,ResolveReplayEvent({K::Number,1},twice.replay));
    Check(clarify && clarify->outcome().stage == S::ChoosePickup &&
          !clarify->choosePickup(twice,2) && !clarify->admitSeek(twice) &&
          clarify->outcome().issue == I::Invalid, "ambiguity picked the wrap-at-end route");

    auto cancelled = make();
    Check(cancelled.admitSeek(during) == 6380 && cancelled.recordSeek(paused,A::Applied), "prepare seek cancellation");
    cancelled.cancel();
    Check(!cancelled.admitPlay(paused) && cancelled.outcome().seek == F::Verified, "cancel skipped partial receipt");
    human = paused; ++human.tab.lease;
    Check(!cancelled.admitSeekRestore(human), "human playback takeover overwritten");
    human = paused; ++human.replay.currentMs;
    Check(!cancelled.admitSeekRestore(human), "an unrelated human seek was overwritten");
    const auto rewind = cancelled.admitSeekRestore(paused);
    Check(rewind && rewind->timeMs == 700 && rewind->playing, "inverse used utterance-start position or lost playback");
    Check(cancelled.recordSeekRestore(during,A::Applied) && cancelled.outcome().seek == F::Restored &&
          cancelled.outcome().playbackStarted == F::None, "restoring prior playback claimed new Play");

    auto late = make();
    Check(late.admitSeek(source) == 6380 && late.recordSeek(paused,A::Applied) && late.admitPlay(paused),
          "prepare late play acknowledgement");
    late.cancel();
    Check(late.outcome().awaitingNativeReceipt && !late.admitSeekRestore(paused) &&
          late.recordPlay(playing,A::Applied) && late.outcome().issue == I::Cancelled &&
          late.outcome().playbackStarted == F::Verified && !late.admitSeekRestore(paused),
          "late acknowledged playback forgot the observed prefix or authorized a rewind");

    auto noProof = make();
    Check(noProof.admitSeek(source) == 6380 && !noProof.recordSeek(playing,A::Applied) &&
          noProof.outcome().seek == F::Unverified && !noProof.admitPlay(paused),
          "an unpaused seek licensed the Play step");
    noProof = make();
    Check(noProof.admitSeek(source) == 6380 && noProof.recordSeek(paused,A::Applied) &&
          noProof.admitPlay(paused), "prepare playback wrap negative");
    auto wrapped = playing; wrapped.replay.currentMs = 0;
    Check(!noProof.recordPlay(wrapped,A::Applied) && !noProof.admitSeekRestore(paused) &&
          noProof.outcome().seek == F::Verified && noProof.outcome().playbackStarted == F::Unverified,
          "wrap or indeterminate playback was declared good and rolled back");
}

} // namespace

int main() {
    try {
        WindowReadBack();
        CancelsAndWindowRestore();
        CopyDependencies();
        AmbiguityAndReadOnly();
        SeekThenPlay();
        std::cout << "Typed plan ledger: " << checks << " checks passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "Check " << checks << ": " << error.what() << '\n';
        return 1;
    }
}
