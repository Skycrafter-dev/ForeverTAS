#include "app/local_result_discovery.h"
#include "app/search_session_store.h"
#include "searches/algorithm_registry.h"
#include "searches/search_runner.h"

#include <QCoreApplication>
#include <QString>
#include <QVariantMap>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {
using namespace forevertas;
using namespace forevertas::app;
using S=LocalResultStatus;
using K=LocalResultScopeKind;
using Select=LocalResultSelection;
int checks=0;
void Check(bool ok,const char *because) {
    ++checks;
    if (!ok) throw std::runtime_error(because);
}
LocalResultContext Scope() {
    return {QStringLiteral("tab-a"),QStringLiteral("tas-a"),QStringLiteral("map-a"),
            QStringLiteral("run-a"),17,23,4,"opaque-current","opaque-history",true,false,
            {QStringLiteral("tas-a"),QStringLiteral("map-a"),QStringLiteral("tab-a"),23},
            {QStringLiteral("tas-a"),QStringLiteral("map-a"),QStringLiteral("old-tab"),4}};
}

// Use the native serialization of a real SearchLiveUpdate and its
// registered TargetColumns, without starting a worker or writing history.
QVariantMap Live(const char *target,double value,quint64 restart=2,int base=4,bool twin=false) {
    SearchRequest request{"",""};
    request.evaluationTarget.id=target;
    request.evaluationTarget.settings=FindEvaluationTarget(target)->defaultSettings;
    SearchLiveUpdate report;
    report.iterations=341u;
    report.mutationImprovementCount=2u;
    report.bestScore=value;
    report.bestEvaluationTimeMs=6380.;
    if (twin) report.approximate=ApproximateResult{value+1.,"comparison",0.003};
    return SearchSessionStore::LiveRow(request,restart,report,base);
}
QVariantMap Archive(QVariantMap row) {
    row.remove(QStringLiteral("running"));
    row.insert(QStringLiteral("inputFile"),QStringLiteral("private-unused-file.txt"));
    row.insert(QStringLiteral("savedUtc"),QStringLiteral("2026-12-16T13:00:00.000Z"));
    return row;
}
LocalResultRequest History(Select select) {
    LocalResultRequest q;
    q.scope=K::SelectedHistory;
    q.selection=select;
    return q;
}

void CurrentJobOnly() {
    const auto c=Scope();
    const auto live=Live(kVelocityEvaluationId,50.);
    const QVariantList others{Archive(Live(kVelocityEvaluationId,100.,20))};
    const auto snap=ReadLocalCachedResults(c,live,others,20,false,false);
    const auto r=DiscoverLocalResult(snap,{});
    Check(r.status==S::Ok && r.result && r.result->identity.provenance==LocalResultProvenance::NativeRetained,
          "current reply did not come from native retained role");
    Check(r.result->primary.displayValue==180. && r.result->primary.unit==QLatin1String("km/h") &&
          r.result->primary.comparisonValue==50.,
          "result speed not converted like the native table");
    Check(r.result->attempts==341 && r.result->reportedImprovements==2 && !r.result->savedInputDeclared,
          "native live counters or saved/retained provenance mixed");
    auto replacement=c;
    replacement.tasId=QStringLiteral("new-tas-at-same-tab");
    Check(DiscoverLocalResult(ReadLocalCachedResults(replacement,live,{},-1,false,false),{}).status==S::Unavailable,
          "retained row survived changing the native TAS owner");
    replacement=c;
    ++replacement.searchSerial;
    Check(DiscoverLocalResult(ReadLocalCachedResults(replacement,live,{},-1,false,false),{}).status==S::Unavailable,
          "old job's cached row was relabelled as a new search");
    replacement=c;
    replacement.historyOwner.mapKey=QStringLiteral("different-map");
    Check(DiscoverLocalResult(ReadLocalCachedResults(replacement,{},others,20,false,false),
                              History(Select::SelectedCompleted)).status==S::Unavailable,
          "other-map history accidentally attached to this tab's current map");
    const auto empty=ReadLocalCachedResults(c,{},others,20,false,false);
    Check(DiscoverLocalResult(empty,{}).status==S::Missing,"empty live job silently selected history");
    auto q=LocalResultRequest{};
    q.expected=c;
    auto switched=c;
    switched.runId=QStringLiteral("different-run");
    Check(DiscoverLocalResult(ReadLocalCachedResults(switched,live,{},-1,false,false),q).status==S::Stale,
          "selected replay changed without a fresh read");
    q.expected.reset();
    q.exactResult=r.result->identity;
    auto progress=live;
    progress[QStringLiteral("attemptsExact")]=QStringLiteral("9007199254740993");
    progress[QStringLiteral("running")]=false;
    const auto same=DiscoverLocalResult(ReadLocalCachedResults(c,progress,{},-1,false,false),q);
    Check(same.status==S::Ok && same.result->attempts==9007199254740993ull && !same.result->live,
          "progress changed retained identity or rounded the exact count");
    const auto changed=Live(kVelocityEvaluationId,51.);
    Check(DiscoverLocalResult(ReadLocalCachedResults(c,changed,{},-1,false,false),q).status==S::Stale,
          "new best was substituted for a specifically bound result");
    q.expected=c;
    switched=c;
    ++switched.searchSerial;
    Check(DiscoverLocalResult(ReadLocalCachedResults(switched,live,{},-1,false,false),q).status==S::Stale,
          "another job adopted a bound result identity");
    auto missing=live;
    missing.remove(QStringLiteral("metrics"));
    Check(DiscoverLocalResult(ReadLocalCachedResults(c,missing,{},-1,false,false),{}).status==S::Missing,
          "native row without a valid metric was reported as retained result");
    const auto approx=DiscoverLocalResult(ReadLocalCachedResults(c,Live(kVelocityEvaluationId,50.,2,3,true),
                                                                 {},-1,false,false),{});
    Check(approx.status==S::Ok && approx.result->approximateComparison && approx.result->fromOlderBase &&
          approx.result->searchedBaseRevision==3,"approximate metadata or earlier base was concealed");
}
void HistoryCompletionAndPageBoundary() {
    const auto c=Scope();
    auto aborted=Archive(Live(kVelocityEvaluationId,200.,22));
    aborted[QStringLiteral("aborted")]=true;
    auto missing=Archive(Live(kVelocityEvaluationId,300.,24));
    missing.remove(QStringLiteral("inputFile"));
    const QVariantList rows{Archive(Live(kVelocityEvaluationId,50.,8)),
                            Archive(Live(kVelocityEvaluationId,55.,9)),aborted,missing};
    auto snap=ReadLocalCachedResults(c,{},rows,8,true,false);
    auto q=History(Select::SelectedCompleted);
    const auto selected=DiscoverLocalResult(snap,q);
    Check(selected.status==S::Ok && selected.result->identity.restart==8 &&
          selected.result->identity.sessionToken=="opaque-history" && selected.result->savedInputDeclared &&
          selected.result->observedSaveUtcMs.has_value(),
          "explicit history selection not kept separate from latest/current");
    q=History(Select::LatestCompleted);
    const auto latest=DiscoverLocalResult(snap,q);
    Check(latest.status==S::Ok && latest.result->identity.restart==9,
          "aborted or missing-input result selected as newest completed");
    snap=ReadLocalCachedResults(c,{},rows,8,false,true);
    Check(DiscoverLocalResult(snap,q).status==S::Incomplete,"newer history page ignored");
    q.viewedPageOnly=true;
    Check(DiscoverLocalResult(snap,q).status==S::Ok,"explicit current-page latest did not work");
    q=History(Select::SelectedCompleted);
    snap=ReadLocalCachedResults(c,{},rows,22,false,false);
    Check(DiscoverLocalResult(snap,q).status==S::Missing,"selected aborted row was treated as completed");
    q=History(Select::LatestCompleted);
    snap=ReadLocalCachedResults(c,{},QVariantList{aborted,missing},-1,true,false);
    Check(DiscoverLocalResult(snap,q).status==S::Incomplete,"no retained result on this page treated as no result everywhere");
}

void NativePrimaryComparators() {
    const auto c=Scope();
    auto q=History(Select::BestDisplayedPrimary);
    // FinishTime is saved in nanoseconds and sorted lower-first.
    auto a=Archive(Live(kPreciseFinishTimeEvaluationId,11000000000.,8));
    auto b=Archive(Live(kPreciseFinishTimeEvaluationId,10000000000.,9));
    const auto fast=DiscoverLocalResult(ReadLocalCachedResults(c,{},QVariantList{a,b},-1,false,false),q);
    Check(fast.status==S::Ok && fast.result->identity.restart==9 &&
          fast.result->primary.displayValue==10. && fast.result->primary.direction==LocalResultDirection::Lower,
          "finish time ranked higher or nanoseconds shown as seconds");
    // Scripted display metrics can move opposite to the objective scores.
    // Use native ColumnsFor in LiveRow, not hand-written direction/index.
    const auto makeScript=[&](double shown,double objective,quint64 restart){
        SearchRequest req{"",""};
        req.evaluationTarget.id=kScriptedTargetEvaluationId;
        req.evaluationTarget.settings={{"script","max car.speed"}};
        SearchLiveUpdate report;
        report.metricValues={shown};report.objectiveScores={objective};
        return Archive(SearchSessionStore::LiveRow(req,restart,report,4));
    };
    a=makeScript(999.,10.,1);b=makeScript(15.,25.,2);
    const auto objective=DiscoverLocalResult(ReadLocalCachedResults(c,{},QVariantList{a,b},-1,false,false),q);
    Check(objective.status==S::Ok && objective.result->identity.restart==2 &&
          objective.result->primary.displayValue==15. && objective.result->primary.comparisonValue==25. &&
          objective.result->primary.objectiveIndex==0,"scripted target was ranked by the displayed metric, not native primary objective key");
    SearchRequest alternate{"",""};
    alternate.evaluationTarget.id=kScriptedTargetEvaluationId;
    alternate.evaluationTarget.settings={{"script","min car.speed"}};
    SearchLiveUpdate different;
    different.metricValues={15.};different.objectiveScores={25.};
    const auto other=Archive(SearchSessionStore::LiveRow(alternate,2,different,4));
    const auto unequal=DiscoverLocalResult(ReadLocalCachedResults(c,{},QVariantList{a,other},-1,false,false),q);
    Check(unequal.status==S::Ambiguous && unequal.choiceCount==2,
          "unlike native scripted objective expressions compared under the same visible column name");
    auto snap=ReadLocalCachedResults(c,{},QVariantList{a,b},-1,true,false);
    Check(DiscoverLocalResult(snap,q).status==S::Incomplete,"display page best represented as whole history");
    q.viewedPageOnly=true;
    Check(DiscoverLocalResult(snap,q).status==S::Ok,"explicit page-local ranking rejected");
    q.viewedPageOnly=false;

    a=Archive(Live(kVelocityEvaluationId,50.,1,2));
    b=Archive(Live(kVelocityEvaluationId,52.,2,3));
    snap=ReadLocalCachedResults(c,{},QVariantList{a,b},-1,false,false);
    auto mix=DiscoverLocalResult(snap,q);
    Check(mix.status==S::Ambiguous && mix.choiceCount==2 && !mix.result,
          "different base revisions compared without scope");
    q.historyBaseRevision=2;
    Check(DiscoverLocalResult(snap,q).result->identity.restart==1,"explicit base filter ignored");
    q.historyBaseRevision.reset();
    b=Archive(Live(kPreciseFinishTimeEvaluationId,10000000000.,2,2));
    snap=ReadLocalCachedResults(c,{},QVariantList{a,b},-1,false,false);
    Check(DiscoverLocalResult(snap,q).status==S::Ambiguous,"unlike objective directions/units mixed");
    b=Archive(Live(kVelocityEvaluationId,50.,2,2));
    snap=ReadLocalCachedResults(c,{},QVariantList{a,b},-1,false,false);
    Check(DiscoverLocalResult(snap,q).status==S::Ambiguous,"true primary tie silently picked a winner");
    b[QStringLiteral("metrics")]=QVariantList{QVariant::fromValue(nullptr)};
    const auto withNull=DiscoverLocalResult(ReadLocalCachedResults(c,{},QVariantList{a,b},-1,false,false),q);
    Check(withNull.status==S::Ok && withNull.result->identity.restart==1,"null metric invented a result");
}
} // namespace

int main(int argc,char **argv) {
    QCoreApplication app(argc,argv);
    try {
        CurrentJobOnly();
        HistoryCompletionAndPageBoundary();
        NativePrimaryComparators();
        std::cout<<"passed "<<checks<<" native read-only result checks\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr<<error.what()<<" (after check "<<checks<<")\n";
        return 1;
    }
}
