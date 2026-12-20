#include "app/app_preferences.h"
#include "app/app_settings.h"
#include "app/guided_run.h"
#include "app/history_model.h"
#include "app/local_checkpoint_comparison.h"
#include "app/local_route_analysis.h"
#include "app/search_session_store.h"
#include "mutations/input_event_formatter.h"
#include "searches/algorithm_registry.h"
#include "test_tabs.h"
#include "viewer/race_viewer_controller.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>

#include <cmath>
#include <functional>
#include <iostream>
#include <stdexcept>

using namespace forevertas;
using namespace forevertas::app;

namespace {
int checks=0;
void Check(bool ok,const char *why) {
    ++checks;
    if (!ok) throw std::runtime_error(why);
}
bool Wait(const std::function<bool()> &ready,int limit=30000) {
    QElapsedTimer clock;
    clock.start();
    while (!ready()) {
        if (clock.elapsed()>limit) return false;
        QEventLoop loop;
        QTimer::singleShot(5,&loop,&QEventLoop::quit);
        loop.exec();
    }
    return true;
}

void RouteClocks() {
    std::vector<viewer::RaceViewerFrame> frames(9);
    for (int i = 0; i < 9; ++i) {
        auto &x = frames[i];
        x.timeMs = i * 10;
        x.position = QVector3D(float(i * 3), float(i * 4), 0);
        x.checkpointsTotal = 2;
        x.checkpointsCollected = (i >= 2) + (i >= 5);
    }
    frames.back().raceCompleted = true;
    frames.back().finishTimeMs = 75u;
    const auto shown = ObserveLocalRoute(frames);
    Check(shown && shown->finished && shown->points.size() == 3 && shown->travelledM == 37.5 &&
          shown->points[0].travelledM == 10 && shown->points[1].travelledM == 25,
          "path length, both pickups and interpolated finish");
    const auto report = DescribeLocalRoute(*shown, 3, 1);
    Check(report.data.value("checkpoint_triggers") == 3 && report.data.value("checkpoints") == 2 &&
          report.text.contains("not road length"), "trigger count must not stand in for pickups");
    auto other = frames;
    other[2].checkpointsCollected = 0;
    other[4].checkpointsCollected = 2;
    other.back().finishTimeMs = 78u;
    const auto pair = CompareLocalRoutes(*shown, *ObserveLocalRoute(other));
    Check(pair && pair->data.value("includes_finish").toBool(), "matching clocks");
    const auto rows = pair->data.value("points").toList();
    Check(rows.size() == 3 && rows[0].toMap().value("lead_ms").toLongLong() == 10 &&
          rows[1].toMap().value("lead_ms").toLongLong() == -10 &&
          rows[1].toMap().value("gain_ms").toLongLong() == -20 &&
          rows[2].toMap().value("lead_ms").toLongLong() == 3, "signed leads and segment gains");
    other.back().finishTimeMs.reset();
    Check(CompareLocalRoutes(*shown, *ObserveLocalRoute(other))->data.value("count").toInt() == 2,
          "never mix sampled and recorded finish clocks");
    other.resize(4);
    Check(CompareLocalRoutes(*shown, *ObserveLocalRoute(other))->data.value("count").toInt() == 1,
          "partial line must stop at last common pickup");
    other[3].checkpointsCollected = 2;
    Check(!ObserveLocalRoute(other), "do not invent simultaneous pickup times");
    other = frames; other[4].timeMs = 41;
    Check(!ObserveLocalRoute(other), "out-of-order sample clock");
    other = frames; other[4].totalLaps = 2;
    Check(!ObserveLocalRoute(other), "cannot merge lap counters");
    other = frames; other[4].checkpointsCollected = 0;
    Check(!ObserveLocalRoute(other), "counter went backwards");
    other = frames; other.back().finishTimeMs = 45;
    Check(!ObserveLocalRoute(other), "impossible finish timestamp");
}

void ClockCounters() {
    using C=LocalPickupClockState;
    auto frame=[](qint64 time,quint32 count) {
        viewer::RaceViewerFrame f;
        f.timeMs=time; f.checkpointsCollected=count; f.checkpointsTotal=1;
        return f;
    };
    Check(ReadObservedSingleCheckpoint({}).status==C::Missing,"empty run gave a pickup");
    Check(ReadObservedSingleCheckpoint({frame(0,0),frame(10,0),frame(20,1)}).timeMs==20,
          "actual contiguous pickup lost");
    Check(ReadObservedSingleCheckpoint({frame(0,0),frame(20,1)}).status==C::Unreliable,
          "sampling gap treated as exact");
    Check(ReadObservedSingleCheckpoint({frame(0,0),frame(10,2)}).status==C::Unreliable,
          "jumped count placeholder treated as exact");
    Check(ReadObservedSingleCheckpoint({frame(0,1),frame(10,1)}).status==C::Unreliable,
          "initial count turned into tick-zero pickup");
    auto finish=frame(10,0);
    finish.raceCompleted=true;
    finish.finishTimeMs=13;
    Check(ReadObservedSingleCheckpoint({frame(0,0),finish}).status==C::Missing,
          "Finish became an ordinary pickup");
    finish.checkpointsCollected=1;
    Check(ReadObservedSingleCheckpoint({frame(0,0),finish}).status==C::Unreliable,
          "ambiguous simultaneous finish/count was labeled an exact pickup");
    auto multilap=frame(0,0);
    multilap.totalLaps=2;
    Check(ReadObservedSingleCheckpoint({multilap,frame(10,1)}).status==C::Unreliable,
          "unidentified laps were matched");
    Check(ReadObservedSingleCheckpoint({frame(0,0),frame(10,0)}).status==C::Missing,
          "unfinished no-pickup run was treated as a measured result");
}

void A12(const QString &packs) {
    using R=LocalCheckpointComparisonReference;
    using S=LocalCheckpointComparisonStatus;
    AppPreferences::Instance().setPacksDirectory(packs);
    AppPreferences::Instance().setCpuWorkerCount(QStringLiteral("1"));
    tests::TestTabs fixture;
    auto &tabs=fixture.tabs();
    auto &guide=GuidedRun::Instance();
    guide.attach(nullptr,fixture.object(),nullptr);
    guide.start();
    Check(Wait([&] { return !guide.opening(); }) && guide.active() && guide.problem().isEmpty(),
          "stock A12 Guide couldn't open");
    auto *const tab=tabs.current();
    auto &search=*tab->controller();
    auto &viewer=*tab->viewer();
    auto *const history=tabs.history();
    Check(Wait([&] { return viewer.loaded() && !viewer.loading() &&
          viewer.localCheckpointTime(0,false)==6380 && history->mapKey()==tab->tas()->mapKey(); }),
          "stock A12 did not expose actual 6380-ms pickup");
    guide.close();
    const auto exactBase=search.baseInputScript();
    std::optional<quint64> settledBase;
    Check(Wait([&] { settledBase=viewer.localSettledInputPreviewSerial(exactBase); return settledBase.has_value(); }),
          "stock A12 Base did not expose a settled native preview epoch");
    Check(!viewer.localSettledInputPreviewSerial(exactBase,true) &&
          !viewer.localSettledInputPreviewSerial(exactBase+QLatin1String("\n# not this base")),
          "settled Base bound an incorrect script or History role");
    viewer.refreshInputPreview();
    Check(!viewer.localSettledInputPreviewSerial(exactBase),"pending Base refresh borrowed prior frames");
    Check(Wait([&] { const auto now=viewer.localSettledInputPreviewSerial(exactBase); return now && now!=settledBase; }),
          "remade Base with identical script borrowed its previous epoch");

    // Real bounded search on the stock map. Delay the donor inputs so the
    // comparison should not be a trivial same-trace equality. Mutation
    // starts after the first checkpoint; no checkpoint is synthesized.
    SearchRequest request{packs.toStdString(),search.replayPath().toStdString()};
    request.backend=PhysicsBackend::OptimizedCpu;
    request.validationSeed=search.validationSeed();
    Check(!request.validationSeed,"fixture should be the stock replay, not an injected-seed run");
    request.simulationHorizonMs=23000;
    auto donor=ParseInputScript(search.baseInputScript().toStdString());
    Check(bool(donor) && !donor.commands.empty(),"stock A12 source inputs did not parse");
    for (auto &command:donor.commands) if (command.userTimeMs>=0) command.userTimeMs+=120;
    request.baseInputCommands=std::move(donor.commands);
    request.modifiers.front().settings["minTimeMs"]="10000";
    request.modifiers.front().settings["maxTimeMs"]="12000";
    auto velocity=FindEvaluationTarget(kVelocityEvaluationId)->defaultSettings;
    velocity["minTimeMs"]="0"; velocity["maxTimeMs"]="23000"; velocity["mode"]="total";
    request.evaluationTarget={kVelocityEvaluationId,velocity};
    SearchRunControl bound;
    bound.iterationLimit=2; bound.sampleBestTimeline=false;
    const auto run=RunSearch(request,&bound);
    Check(run.iterations==2 && !run.bestInputs.empty() && std::isfinite(run.bestScore),
          "no completed native result for isolated History");
    SearchTags tags;
    tags.tasId=tab->tas()->id(); tags.tasName=tab->tas()->name(); tags.tabId=tab->id();
    tags.tabName=tab->name(); tags.mapKey=tab->tas()->mapKey(); tags.mapName=tab->tas()->mapName(); tags.searchId=1;
    const auto archive=SearchSessionStore::Create(request,tags);
    SearchSessionStore::SaveCycle(archive,request,1,run,tab->tas()->baseRevision());
    SearchLiveUpdate aborted;
    aborted.bestScore=run.bestScore; aborted.bestInputs=run.bestInputs; aborted.iterations=run.iterations;
    SearchSessionStore::SaveAbortedCycle(archive,request,2,aborted,tab->tas()->baseRevision());
    history->reload();
    Check(Wait([&] { return history->indexOf(archive.directory,2)>=0; }),"actual saved archive absent from History");
    const auto key=history->get(history->indexOf(archive.directory,1)).value("key").toString();
    const auto abortedKey=history->get(history->indexOf(archive.directory,2)).value("key").toString();
    Check(!key.isEmpty() && !abortedKey.isEmpty(),"failed native row identity");
    auto inspect=[&](const LocalCheckpointComparisonSelection &selection,const LocalCheckpointComparisonPin *pinned=nullptr) {
        return InspectLocalCheckpointComparison(tabs,selection,pinned);
    };
    const LocalCheckpointComparisonSelection wanted{key,1,R::LoadedComparisonCar};
    Check(inspect({}).status==S::ClarifyHistory && inspect({key,1,R::Unspecified}).status==S::ClarifyReference,
          "implicit row/reference chosen");
    Check(search.selectHistoryRow(archive.directory,2) && inspect({abortedKey,1,R::LoadedComparisonCar}).status==S::ClarifyHistory,
          "aborted archive treated as a completed result");
    Check(search.selectHistoryRow(archive.directory,1),"cannot select actual result row");
    Check(inspect(wanted).status==S::ClarifyReference,"current base or no car assumed to be the reference");

    // Same exact stock replay as the reference; this is normal existing
    // user action in a fixture, not something the comparison query does.
    viewer.loadComparison(search.replayPath());
    Check(Wait([&] { return !viewer.comparisonLoading() && !viewer.comparisonName().isEmpty(); }),
          "existing Comparison car did not load");
    Check(inspect(wanted).status==S::Unavailable,"old Base 'preview' accepted as History trace");
    const auto inputs=search.selectedInputsText();
    Check(!inputs.isEmpty() && inputs!=search.baseInputScript(),"the saved input origin is not distinct");
    viewer.setPreviewingHistory(true);
    Check(inspect(wanted).status==S::Unavailable,"role change alone qualified stale frames");
    viewer.setPreviewInputScript(inputs);
    viewer.setSelectedRunId(QStringLiteral("preview"));
    Check(inspect(wanted).status==S::Unavailable,"still building preview was treated as complete");

    LocalCheckpointComparisonReply first;
    const bool ready=Wait([&] { first=inspect(wanted); return first.status==S::Ready; });
    if (!ready) {
        const auto raw=viewer.localPlayedCheckpointPair(inputs);
        std::cerr << "Native comparison unavailable: " << first.message.toStdString()
                  << "; state=" << static_cast<int>(raw.status) << " activeClock="
                  << viewer.localCheckpointTime(0,false).value_or(-1) << '\n';
    }
    Check(ready && first.bound && first.deltaMs,"actual same-map History preview and reference did not bind");
    const auto pin=*first.bound;
    Check(pin.played.comparisonPickupMs==6380 && pin.played.historyPickupMs &&
          *pin.played.historyPickupMs!=6380 && *first.deltaMs==6380-*pin.played.historyPickupMs,
          "native clocks or signed delta do not show the actual two sources");
    const auto time=viewer.timeMs();
    const auto setup=tab->setup()->values();
    const auto baseRevision=tab->tas()->baseRevision();
    const auto searchSerial=search.searchSerial();
    Check(inspect(wanted,&pin).deltaMs==first.deltaMs && viewer.timeMs()==time &&
          tab->setup()->values()==setup && tab->tas()->baseRevision()==baseRevision &&
          search.searchSerial()==searchSerial && viewer.selectedRunId()=="preview",
          "query altered source playback/selection/setup or search");
    std::cout << "A12 verified: " << first.message.toStdString() << " Signed delta=" << *first.deltaMs << " ms.\n";

    viewer.refreshInputPreview();
    Check(inspect(wanted,&pin).status==S::Stale,"pending brief replay replacement wasn't stale");
    Check(Wait([&]{return inspect(wanted).status==S::Ready;}) && inspect(wanted,&pin).status==S::Stale,
          "same-input remake was treated as original evidence");
    viewer.setPreviewingHistory(false);
    viewer.setPreviewingHistory(true);
    Check(inspect(wanted).status==S::Unavailable,"Base/History role ABA requalified a prior trace");
    viewer.refreshInputPreview();
    Check(Wait([&]{return inspect(wanted).status==S::Ready;}),"new native History trace did not settle");
    const auto fresh=inspect(wanted).bound;
    Check(fresh && inspect({key,2,R::LoadedComparisonCar},&*fresh).status==S::Stale,
          "revoked explicit choice stayed current");
    viewer.removeComparison();
    Check(inspect(wanted).status==S::ClarifyReference && inspect(wanted,&*fresh).status==S::Stale,
          "removed reference was substituted with Base or History");
}
} // namespace

int main(int argc,char **argv) {
    QGuiApplication app(argc,argv);
    if (app.arguments().size()!=2) {
        std::cerr << "Use --clock-only or pass the stock A12 Guide Packs directory.\n";
        return 2;
    }
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("LocalReplayComparison"));
    QTemporaryDir temporarySettings;
    if (!temporarySettings.isValid()) return 2;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temporarySettings.path());
    AppSettings::Instance().clear();
    try {
        ClockCounters();
        RouteClocks();
        if (app.arguments().at(1)!=QLatin1String("--clock-only")) A12(app.arguments().at(1));
        std::cout << "PASS: " << checks << " replay comparison checks\n";
        return 0;
    } catch (const std::exception &problem) {
        std::cerr << "FAIL after " << checks << " checks: " << problem.what() << '\n';
        return 1;
    }
}
