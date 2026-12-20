#include "app/replay_event_reference.h"

#include <iostream>
#include <limits>
#include <stdexcept>

using namespace forevertas::app;

namespace {
using Kind = ReplayEventKind;
using Status = ReplayEventStatus;
using Issue = ReplayEventIssue;
int checks = 0;
void Check(bool ok, const char *why) {
    ++checks;
    if (!ok) throw std::runtime_error(why);
}

void Is(const ReplayEventResolution &r, Status status, std::optional<qint64> target, const char *why) {
    Check(r.status == status && r.timeMs == target &&
          (status == Status::Unique) == r.selectedOrdinal.has_value() &&
          (status == Status::Unique) == r.sourceTimeMs.has_value(), why);
}

void Reject(const ReplayEventResolution &r, Issue issue, const char *why) {
    Check(r.status == (issue == Issue::ReplayChanged ? Status::Stale : Status::Invalid) && r.issue == issue &&
          !r.timeMs && !r.sourceTimeMs && !r.exactFinishTimeMs && !r.selectedOrdinal && r.candidates.empty(), why);
}

void OrderedPickups() {
    // IDs are deliberately out of order and repeated. The finish is
    // recorded separately and must never consume a pickup ordinal.
    ReplayEventSnapshot run{{"preview",7,1},110,1000,10,
        {{2,100,false},{9,200,false},{2,300,false},{5,400,false},{0,999,true,true}}};
    Is(ResolveReplayEvent({Kind::Number,2},run),Status::Ambiguous,{},"repeated CP 2 must ask");
    Is(ResolveReplayEvent({Kind::Number,9},run),Status::Unique,200,"displayed CP 9");
    const auto second=ResolveReplayEvent({Kind::Ordinal,2,-10},run);
    Is(second,Status::Unique,190,"one tick before the second pickup");
    Check(second.selectedOrdinal==2 && second.candidates.size()==1 && second.candidates[0].index==9,
          "second pickup was rebound to a displayed number");
    Is(ResolveReplayEvent({Kind::Ordinal,3},run),Status::Unique,300,"repeated number by occurrence");
    Is(ResolveReplayEvent({Kind::Ordinal,5},run),Status::Missing,{},"the finish is not a fifth pickup");
    Reject(ResolveReplayEvent({Kind::Ordinal,0},run),Issue::BadReference,"zero ordinal");
    Reject(ResolveReplayEvent({Kind::Ordinal,-2},run),Issue::BadReference,"negative ordinal");
    auto changed=run;
    changed.identity.runRevision++;
    Reject(RevalidateReplayEvent(second,changed),Issue::ReplayChanged,"stale occurrence");
    changed=run;
    changed.splits[3].timeMs=50;
    Reject(ResolveReplayEvent({Kind::Ordinal,2},changed),Issue::BadSplit,"invalid later pickup was ignored");
    changed=run;
    changed.splits[2].timeMs=200;
    for (const int which:{2,3}) {
        const auto tied=ResolveReplayEvent({Kind::Ordinal,which},changed);
        Is(tied,Status::Ambiguous,{},"simultaneous pickups must not be arbitrarily ordered");
        Check(tied.matchCount==2 && tied.candidates.front().ordinal==2 && tied.candidates.back().ordinal==3,
              "only one side of the tied group was retained");
    }
    Is(ResolveReplayEvent({Kind::Ordinal,4},changed),Status::Unique,400,"tied pickups still both count");
    run.splits.clear();
    for (int i=1;i<=16;++i) run.splits.push_back({1,i*10,false});
    Is(ResolveReplayEvent({Kind::Ordinal,12},run),Status::Unique,120,
       "occurrence was looked up only in the short clarification list");
}

void NativeClock() {
    // The A12 guide picks up CP 1 at tick 638. The independent finish clock
    // is off-grid: 19.099 s, while the last visible sample is at 19.090 s.
    ReplayEventSnapshot run{{"preview", 7, 2}, 80, 19090, 10, {{1,6380,false}, {0,19099,true}}};
    for (auto k : {Kind::Only, Kind::Next, Kind::First, Kind::Last, Kind::Number}) {
        const auto r = ResolveReplayEvent({k, k == Kind::Number ? 1 : 0}, run);
        Is(r, Status::Unique, 6380, "A12 pickup");
        Check(r.issue == Issue::None && r.matchCount == 1 && r.selectedOrdinal == 1 &&
              r.candidates.size() == 1 && r.candidates[0] == ReplayEventCandidate{1,1,6380}, "A12 identity");
    }
    const auto justBefore = ResolveReplayEvent({Kind::Next,0,-run.tickMs}, run);
    Is(justBefore, Status::Unique, 6370, "just before is one native tick");
    Check(justBefore.candidates.front().timeMs == 6380 && justBefore.sourceTimeMs == 6380, "lost original anchor");
    Is(ResolveReplayEvent({Kind::Number,1,220}, run), Status::Unique, 6600, "offset uses event not cursor");
    Is(ResolveReplayEvent({Kind::Only,0,-6380}, run), Status::Unique, 0, "zero is a valid destination");
    Is(ResolveReplayEvent({Kind::Only,0,12710}, run), Status::Unique, 19090, "last native tick");
    Reject(ResolveReplayEvent({Kind::Only,0,12720}, run), Issue::OutsideRun, "past final native sample");
    Is(ResolveReplayEvent({Kind::Previous}, run), Status::Missing, {}, "before first");
    Is(ResolveReplayEvent({Kind::Current}, run), Status::Missing, {}, "not on a pickup");
    run.currentMs = 6380;
    Is(ResolveReplayEvent({Kind::Current}, run), Status::Unique, 6380, "exact pickup");
    Is(ResolveReplayEvent({Kind::Next}, run), Status::Missing, {}, "Finish is not the next pickup");
    Is(ResolveReplayEvent({Kind::Previous}, run), Status::Missing, {}, "previous must be strict");
    run.currentMs = 6381;
    Is(ResolveReplayEvent({Kind::Previous}, run), Status::Unique, 6380, "fractional-tick cursor");
    run.splits = {{0,19099,true}};
    for (auto k : {Kind::Only, Kind::Next, Kind::Previous, Kind::Current, Kind::First, Kind::Last, Kind::Number})
        Is(ResolveReplayEvent({k,k==Kind::Number ? 1 : 0}, run), Status::Missing, {}, "finish-only");
    run.splits.clear();
    Is(ResolveReplayEvent({}, run), Status::Missing, {}, "no marks");
}

void RepeatedPickups() {
    ReplayEventSnapshot run{{"best",1,15}, 250, 1000, 10,
        {{1,100,false},{2,200,false},{1,300,false},{2,400,false},{0,999,true}}};
    const auto any = ResolveReplayEvent({}, run);
    Is(any, Status::Ambiguous, {}, "bare pickup should not guess");
    Check(any.matchCount == 4 && any.candidates.size() == 4, "bare pickup choices");
    Is(ResolveReplayEvent({Kind::First}, run), Status::Unique, 100, "first");
    Is(ResolveReplayEvent({Kind::Previous}, run), Status::Unique, 200, "previous");
    Is(ResolveReplayEvent({Kind::Next}, run), Status::Unique, 300, "next");
    Is(ResolveReplayEvent({Kind::Last}, run), Status::Unique, 400, "last is not previous or finish");
    Is(ResolveReplayEvent({Kind::Number,9}, run), Status::Missing, {}, "missing checkpoint number");
    const auto cp = ResolveReplayEvent({Kind::Number,1,-20},run);
    Is(cp, Status::Ambiguous, {}, "CP 1 repeats");
    Check(cp.matchCount == 2 && cp.candidates == std::vector<ReplayEventCandidate>{{1,1,100},{3,1,300}},
          "selection uses stable global ordinal, not an ambiguous CP id");
    Is(RevalidateReplayEvent(cp,run), Status::Ambiguous, {}, "must still ask");
    Reject(RevalidateReplayEvent(cp,run,2), Issue::UnknownChoice, "ordinal belongs to another number");
    const auto second = RevalidateReplayEvent(cp,run,3);
    Is(second, Status::Unique, 280, "selected later lap, then offset");
    Check(second.selectedOrdinal == 3 && second.candidates[1].timeMs == 300, "preserve selected occurrence");
    Is(RevalidateReplayEvent(second,run), Status::Unique, 280, "revalidate after choice");
    Reject(RevalidateReplayEvent(second,run,1), Issue::UnknownChoice, "no rebinding a choice");
    const auto partlyOutside = ResolveReplayEvent({Kind::Number,1,-150},run);
    Is(partlyOutside, Status::Ambiguous, {}, "don't silently discard earlier pickup");
    Reject(RevalidateReplayEvent(partlyOutside,run,1), Issue::OutsideRun, "invalid selected offset");
    Is(RevalidateReplayEvent(partlyOutside,run,3), Status::Unique, 150, "valid selected offset");
    run.splits = {{1,100,false},{2,100,false},{3,300,false},{4,300,false}};
    for (auto k : {Kind::Next,Kind::Previous,Kind::First,Kind::Last}) {
        const auto group = ResolveReplayEvent({k},run);
        Is(group, Status::Ambiguous, {}, "simultaneous checkpoints");
        Check(group.matchCount == 2, "wrong simultaneous group");
    }
    run.splits.clear();
    for (int n=1; n<=90; ++n) run.splits.push_back({1, 10*n, false});
    const auto many = ResolveReplayEvent({Kind::Number,1},run);
    Check(many.matchCount == 90 && many.candidates.size() == kReplayEventChoiceLimit, "bound clarification list");
    Reject(RevalidateReplayEvent(many,run,90), Issue::UnknownChoice, "hidden choice");
    Is(ResolveReplayEvent({Kind::Last},run), Status::Unique, 900, "truncation must not change final pickup");
}

void ActualFinish() {
    const ReplayEventSnapshot a12{{"preview", 5, 14}, 80, 19090, 10, {{1,6380,false}, {0,19099,true,true}}};
    const auto finish = ResolveReplayEvent({Kind::Finish}, a12);
    Is(finish, Status::Unique, 19090, "A12 actual finish uses containing frame");
    Check(finish.sourceTimeMs == 19099 && finish.exactFinishTimeMs == 19099 && finish.selectedOrdinal == 0 &&
          finish.matchCount == 1 && finish.candidates == std::vector<ReplayEventCandidate>{{0,0,19099,true}},
          "A12 finish clock must not be rounded");
    const auto prior = ResolveReplayEvent({Kind::Finish,0,-10}, a12);
    Is(prior, Status::Unique, 19080, "seek-grid offset before finish");
    Check(prior.sourceTimeMs == 19099 && prior.exactFinishTimeMs == 19099,
          "report source finish, not seek offset");
    Is(ResolveReplayEvent({Kind::Finish,0,-19090}, a12), Status::Unique, 0, "earliest in-bounds offset");
    Reject(ResolveReplayEvent({Kind::Finish,0,-19100}, a12), Issue::OutsideRun, "offset before start");
    Reject(ResolveReplayEvent({Kind::Finish,0,10}, a12), Issue::OutsideRun, "offset beyond terminal sample");
    Reject(ResolveReplayEvent({Kind::Finish,0,-1}, a12), Issue::UnalignedOffset, "never round requested offset");
    Reject(ResolveReplayEvent({Kind::Finish,1}, a12), Issue::BadReference, "finish has no checkpoint number");
    Is(ResolveReplayEvent({Kind::Last}, a12), Status::Unique, 6380, "finish does not replace last checkpoint");

    auto now = a12;
    now.currentMs = 18000;  // ordinary playback or our own preparatory seek
    Is(RevalidateReplayEvent(finish, now), Status::Unique, 19090, "finish remains at its pinned event");
    Reject(RevalidateReplayEvent(finish, now, 0), Issue::UnknownChoice, "finish is not a clarification choice");
    ++now.identity.runRevision;
    Reject(RevalidateReplayEvent(finish, now), Issue::ReplayChanged, "same run id, changed revision");
    now = a12;
    now.splits.back().timeMs = 19098;
    Reject(RevalidateReplayEvent(finish, now), Issue::ReplayChanged, "same target tick, changed actual finish");
    auto forged = finish;
    forged.sourceTimeMs = 19090;
    Reject(RevalidateReplayEvent(forged, a12), Issue::ReplayChanged, "prepared clock must not be replaced");
    forged = finish;
    forged.exactFinishTimeMs.reset();
    Reject(RevalidateReplayEvent(forged, a12), Issue::ReplayChanged, "prepared provenance must not be replaced");
    now = a12;
    now.splits.back().hasRecordedFinishTime = false;
    Reject(RevalidateReplayEvent(finish, now), Issue::ReplayChanged, "recorded finish changed to unverified marker");
    now.splits.back().timeMs = 19090;
    const auto completionSample = ResolveReplayEvent({Kind::Finish}, now);
    Is(completionSample, Status::Unique, 19090, "a completed run without a finish clock is still seekable");
    Check(completionSample.sourceTimeMs == 19090 && !completionSample.exactFinishTimeMs,
          "never present a sampled completion as the actual finish clock");
    now.splits.back().hasRecordedFinishTime = true;
    const auto exactlyOnTick = ResolveReplayEvent({Kind::Finish}, now);
    Check(exactlyOnTick.exactFinishTimeMs == 19090, "recorded finish on a native tick is still exact");

    now = a12;
    now.splits.pop_back();
    now.currentMs = now.durationMs;
    const auto unfinished = ResolveReplayEvent({Kind::Finish}, now);
    Is(unfinished, Status::Missing, {}, "unfinished run has an end, not a finish");
    Check(unfinished.issue == Issue::NoFinish && !unfinished.matchCount && unfinished.candidates.empty(),
          "explicit absence, no guessed clock");
    Reject(RevalidateReplayEvent(finish, now), Issue::ReplayChanged, "previous finish disappeared");
    now.identity = {};
    Reject(ResolveReplayEvent({Kind::Finish}, now), Issue::BadSnapshot, "no selected run differs from unfinished");

    now = a12;
    now.splits.insert(now.splits.begin(), {0,19099,true});
    Reject(ResolveReplayEvent({Kind::Finish}, now), Issue::BadSplit, "duplicate native finish markers");
    Is(ResolveReplayEvent({Kind::Only}, now), Status::Unique, 6380, "finish records can't poison a pickup");
    for (const auto split : {ReplayEventSplit{1,19099,true}, {0,-1,true}, {0,19100,true},
                             {0,std::numeric_limits<qint64>::max(),true}}) {
        now = a12;
        now.splits.back() = split;
        Reject(ResolveReplayEvent({Kind::Finish}, now), Issue::BadSplit, "invalid finish marker");
    }

    // Keep an off-grid finish exact even if additional frames exist, where
    // rounding to nearest would advance beyond it.
    now = a12;
    now.durationMs = 19120;
    const auto positive = ResolveReplayEvent({Kind::Finish,0,10}, now);
    Is(positive, Status::Unique, 19100, "positive offset into known following frames");
    Check(positive.sourceTimeMs == 19099, "no fabricated aligned finish");
    now.splits.front() = {0,19090,true};
    now.splits.resize(1);
    Is(ResolveReplayEvent({Kind::Finish}, now), Status::Unique, 19090, "a finish-only run can really finish");
    Is(ResolveReplayEvent({Kind::Next}, now), Status::Missing, {}, "finish-only still has no next pickup");

    now = {{"best",1,1}, 0, 0, 10, {{0,0,true}}};
    Is(ResolveReplayEvent({Kind::Finish}, now), Status::Unique, 0, "zero is a valid native event clock");
    const auto limit = std::numeric_limits<qint64>::max();
    now.durationMs = limit;
    now.tickMs = 1;
    now.splits.front().timeMs = limit;
    const auto maxClock = ResolveReplayEvent({Kind::Finish}, now);
    Is(maxClock, Status::Unique, limit, "integer clock kept exact up to the largest tick");
    Check(maxClock.sourceTimeMs == limit, "no floating-point conversion");
    Is(ResolveReplayEvent({Kind::Finish,0,-limit}, now), Status::Unique, 0, "maximum negative in-bounds offset");
    Reject(ResolveReplayEvent({Kind::Finish,0,1}, now), Issue::OutsideRun, "positive overflow is refused");
    Reject(ResolveReplayEvent({Kind::Finish,0,std::numeric_limits<qint64>::min()}, now),
           Issue::OutsideRun, "negative overflow is refused");
}

void StaleAndInvalid() {
    const ReplayEventSnapshot run{{"preview",2,4}, 40, 1000, 10, {{1,100,false},{2,500,false}}};
    const auto bound = ResolveReplayEvent({Kind::Next,0,30},run);
    auto now = run;
    now.currentMs = 130;  // our preview seek or ordinary playback
    Is(RevalidateReplayEvent(bound,now), Status::Unique, 130, "next must not retarget");
    Is(ResolveReplayEvent({Kind::Next,0,30},now), Status::Unique, 530, "fresh utterance has its own cursor");
    const auto changed = [&](ReplayEventSnapshot fresh) {
        Reject(RevalidateReplayEvent(bound,fresh), Issue::ReplayChanged, "changed run must fail closed");
    };
    now = run; now.identity.runId = "best"; changed(now);
    now = run; ++now.identity.loadSerial; changed(now);
    now = run; ++now.identity.runRevision; changed(now);
    now = run; now.tickMs = 5; changed(now);
    now = run; now.durationMs = 990; changed(now);
    now = run; now.splits[0].timeMs = 90; changed(now);
    now = run; now.splits[0].index = 2; changed(now);
    now = run; now.splits.clear(); changed(now);
    auto altered = bound;
    altered.timeMs = 140;
    Reject(RevalidateReplayEvent(altered,run), Issue::ReplayChanged, "don't trust a changed target");
    const auto stale = RevalidateReplayEvent(bound,now);
    Reject(RevalidateReplayEvent(stale,run), Issue::ReplayChanged, "cannot resurrect a stale action");
    now = run; now.identity.runId.clear();
    Reject(ResolveReplayEvent({},now),Issue::BadSnapshot,"not loaded");
    now = run; now.identity.runRevision = 0;
    Reject(ResolveReplayEvent({},now),Issue::BadSnapshot,"missing revision");
    now = run; now.tickMs = 0;
    Reject(ResolveReplayEvent({},now),Issue::BadSnapshot,"bad native clock");
    now = run; now.currentMs = 1001;
    Reject(ResolveReplayEvent({},now),Issue::BadSnapshot,"cursor out of range");
    for (auto ref : {ReplayEventReference{Kind::Number,0}, ReplayEventReference{Kind::Number,-1},
                     ReplayEventReference{Kind::Only,1}, ReplayEventReference{static_cast<Kind>(27)}})
        Reject(ResolveReplayEvent(ref,run), Issue::BadReference, "invalid reference");
    for (auto split : {ReplayEventSplit{1,90,false}, ReplayEventSplit{1,255,false},
                       ReplayEventSplit{0,500,false}, ReplayEventSplit{2,1100,false}, ReplayEventSplit{1,-10,false}}) {
        now = run; now.splits[1] = split;
        Reject(ResolveReplayEvent({Kind::First},now),Issue::BadSplit,"malformed later split");
    }
    Reject(ResolveReplayEvent({Kind::First,0,1},run),Issue::UnalignedOffset,"no rounding offsets");
    Reject(ResolveReplayEvent({Kind::First,0,-110},run),Issue::OutsideRun,"no clamping before run");
    Reject(ResolveReplayEvent({Kind::First,0,910},run),Issue::OutsideRun,"no clamping past run");
    now = run; now.tickMs = 1;
    for (auto delta : {std::numeric_limits<qint64>::min(), std::numeric_limits<qint64>::max()})
        Reject(ResolveReplayEvent({Kind::First,0,delta},now),Issue::OutsideRun,"offset overflow");
}
}  // namespace

int main() {
    try {
        OrderedPickups();
        NativeClock();
        RepeatedPickups();
        ActualFinish();
        StaleAndInvalid();
        std::cout << "Replay event references: " << checks << " passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "Check " << checks << ": " << error.what() << '\n';
        return 1;
    }
}
