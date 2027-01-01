// A built-in setup (Search > Built-in setups) on a real map: applied to a
// tab on a replay's TAS like a pasted settings code, its map-specific part
// (a point, a box, a window near the run) placed from the base run, then
// searched on the CPU for a few seconds: it must find an improvement.
// speed-box searches from a fixed seed within an attempt budget instead
// (SECONDS is then only a guard against a hang), so a loaded computer that
// runs fewer attempts per second cannot fail it.
//
//   forevertas-built-in-setups-tests PACKS REPLAY SETUP_ID [SECONDS [SEED]]
//   (SEED: uberbug's point seed or speed-box's steering seed)
#include "app/app_preferences.h"
#include "app/app_settings.h"
#include "app/history_model.h"
#include "app/share_codes.h"
#include "app/tab_manager.h"
#include "app/tas_library.h"
#include "viewer/race_viewer_controller.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <cmath>
#include <cstdio>
#include <functional>

using namespace forevertas;
using namespace forevertas::app;

namespace {

bool WaitFor(const std::function<bool()> &done, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeoutMs) return false;
        QEventLoop loop;
        QTimer::singleShot(10, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return true;
}

QString Ms(qint64 value) { return QString::number(value / 10 * 10); }

}  // namespace

int main(int argc, char **argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: forevertas-built-in-setups-tests PACKS REPLAY SETUP_ID [SECONDS [SEED]]\n");
        return 2;
    }
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("BuiltInSetupsTests"));
    QStandardPaths::setTestModeEnabled(true);
    AppSettings::Instance().clear();
    QTemporaryDir root;
    qputenv("FOREVERTAS_AUTORESTARTS_ROOT", root.path().toUtf8());
    const QString packs = QString::fromLocal8Bit(argv[1]);
    const QString replay = QString::fromLocal8Bit(argv[2]);
    const QString setup = QString::fromLocal8Bit(argv[3]);
    const int seconds = argc > 4 ? std::atoi(argv[4]) : 15;
    const bool speedBox = setup == QLatin1String("speed-box");
    // speed-box: seed 18 finds its first improvement (score 66.30 -> 66.74 into the box on primary.Replay.Gbx) within
    // about 250..400 attempts on every run and every load; the budget leaves room for eight times that
    constexpr double kSpeedBoxAttempts = 3000;
    bool validSeed = false;
    const auto pointSeed = (argc > 5 ? QString::fromLocal8Bit(argv[5])
                                     : speedBox ? QStringLiteral("18") : QStringLiteral("1179926867")).toUInt(&validSeed);
    if (!validSeed || argc > 6 || (argc > 5 && setup != QStringLiteral("uberbug") && !speedBox)) return 2;
    AppPreferences::Instance().setPacksDirectory(packs);
    AppPreferences::Instance().setCpuWorkerCount(QString::number(std::max(2, QThread::idealThreadCount())));

    TasLibrary library;
    TabManager tabs(library);
    tabs.restore();
    QVariantMap plan;
    QObject::connect(&tabs, &TabManager::openReady, [&plan](const QVariantMap &value) { plan = value; });
    tabs.prepareOpen(replay);
    WaitFor([&] { return !plan.isEmpty(); }, 30000);
    TabSession *const tab = tabs.tabAt(tabs.openPrepared(plan, QStringLiteral("new"), false));
    if (tab == nullptr) return 1;
    SearchController *const search = tab->controller();

    // the base run: its finish and where the car is along it
    viewer::RaceViewerController run;
    run.setSimulationHorizonMs(120000);
    // The Point-based Uberbug preset promises a point search, not an
    // improvement against an arbitrary already-fast replay. On the real map
    // take an independent straight reference, then give the search an input
    // with an intentionally wide turn. The ordinary pass must recover toward
    // the reference; the test does not supply a winning attempt or score.
    const bool pointFixture = setup == QLatin1String("uberbug");
    const QString straight = QStringLiteral("0.00 press up\n1.00 steer 0\n");
    run.setPreviewInputScript(pointFixture ? straight : tab->tas()->baseScript());
    run.loadMap(packs, replay);
    WaitFor([&] { return run.loaded() && !run.loading() && run.hasTrajectoryForRun(QStringLiteral("preview")); }, 40000);
    run.setSelectedRunId(QStringLiteral("preview"));
    const qint64 end = run.durationMs();

    ShareCodes &codes = *qobject_cast<ShareCodes *>(tabs.shareCodes());
    // read off the UI thread, like a paste
    if (!codes.useBuiltInSetup(setup) || !WaitFor([&codes] { return !codes.reading(); }, 10000) ||
        !codes.applySettings(0, false)) {
        std::printf("FAIL the setup %s does not apply\n", qPrintable(setup));
        return 1;
    }
    // what a TASer sets before starting: the map-specific part
    QString placed;
    const auto window = [&](qint64 from, qint64 to) {
        search->setEvaluationTargetSetting(QStringLiteral("minTimeMs"), Ms(from));
        search->setEvaluationTargetSetting(QStringLiteral("maxTimeMs"), Ms(to));
    };
    const auto steering = [&](qint64 from, qint64 to) {
        while (search->modifierPasses().size() > 1) search->removeModifierPass(search->modifierPasses().size() - 1);
        search->setModifierPassId(0, QStringLiteral("random-steering"));
        search->setModifierPassSetting(0, QStringLiteral("minTimeMs"), Ms(from));
        search->setModifierPassSetting(0, QStringLiteral("maxTimeMs"), Ms(to));
    };
    const qint64 at = std::min<qint64>(end - 500, 6000);
    const QVector3D there = run.selectedRunPositionAt(static_cast<double>(at));
    if (setup == QLatin1String("finish-time")) {
        steering(end - 3000, end - 100);
        search->setSimulationHorizonMs(Ms(end + 1000));
        placed = QStringLiteral("steering in the last 3 s, finish %1 ms").arg(end);
    } else if (setup == QLatin1String("speed-box")) {
        search->cuboidTargets()->addTarget(there.x(), there.y(), there.z());
        for (const char *axis : {"sizeX", "sizeY", "sizeZ"})
            search->setEvaluationTargetSetting(QString::fromLatin1(axis), QStringLiteral("24"));
        search->setEvaluationTargetSetting(QStringLiteral("centerX"), QString::number(there.x()));
        search->setEvaluationTargetSetting(QStringLiteral("centerY"), QString::number(there.y()));
        search->setEvaluationTargetSetting(QStringLiteral("centerZ"), QString::number(there.z()));
        steering(at - 2000, at - 300);
        search->setRandomizeSeedsOnStart(false);
        search->setModifierPassSetting(0, QStringLiteral("seed"), QString::number(pointSeed));
        search->setSimulationHorizonMs(Ms(at + 1500));
        placed = QStringLiteral("a box on the run at %1 ms, seed %2").arg(at).arg(pointSeed);
    } else if (setup == QLatin1String("checkpoint-distance")) {
        search->setEvaluationTargetSetting(QStringLiteral("checkpointIndex"), QStringLiteral("1"));
        // (a replay may not steer in its first 1.5 s: random steering then has nothing to alter)
        search->setBaseInputScript(QStringLiteral("0.00 press up\n0.50 steer 30000\n1.00 steer 0\n"));
        window(1500, 2000);
        steering(0, 1500);
        search->setSimulationHorizonMs(QStringLiteral("2000"));
        placed = QStringLiteral("checkpoint 1, judged 1.5 to 2 s");
    } else if (setup == QLatin1String("uberbug")) {
        constexpr qint64 sample = 1800;
        if (!run.loaded() || !run.hasTrajectoryForRun(QStringLiteral("preview")) || end < sample ||
            (run.selectedRunPositionAt(sample)-run.selectedRunPositionAt(1000)).length() < 0.1f) {
            std::fprintf(stderr, "Point fixture requires a moving car in the first 1.8 s\n");
            return 1;
        }
        const QVector3D point = run.selectedRunPositionAt(sample);
        search->setBaseInputScript(QStringLiteral("0.00 press up\n1.00 steer 65536\n"));
        search->setEvaluationTargetSetting(QStringLiteral("x"), QString::number(point.x(), 'g', 9));
        search->setEvaluationTargetSetting(QStringLiteral("y"), QString::number(point.y(), 'g', 9));
        search->setEvaluationTargetSetting(QStringLiteral("z"), QString::number(point.z(), 'g', 9));
        window(sample - 10, sample + 10);
        // Exactly one eligible analog input, unlike a replay-derived window
        // which may contain no analog steer at all.
        steering(900, 1100);
        search->setRandomizeSeedsOnStart(false);
        search->setModifierPassSetting(0, QStringLiteral("seed"), QString::number(pointSeed));
        search->setSimulationHorizonMs(Ms(sample + 20));
        placed = QStringLiteral("the independently driven reference point at 1800 ms");
    } else if (setup == QLatin1String("nose-down")) {
        window(at - 300, at);
        steering(at - 1500, at - 300);
        search->setSimulationHorizonMs(Ms(at));
        placed = QStringLiteral("judged %1 to %2 ms").arg(at - 300).arg(at);
    } else {
        placed = QStringLiteral("nothing (anchored at the start)");
    }
    if (pointFixture) AppPreferences::Instance().setCpuWorkerCount(QStringLiteral("1"));
    search->setSimulationBackendId(pointFixture ? QStringLiteral("optimized-cpu") : QStringLiteral("multi-threaded-cpu"));
    if (!search->canStart()) {
        std::printf("FAIL %s: the search can't start: %s\n", qPrintable(setup), qPrintable(search->validationMessage()));
        return 1;
    }
    // the base's own score, to compare
    search->evaluateBase();
    WaitFor([&] { return !search->evaluatingBase(); }, 30000);
    const QVariantMap evaluatedBase = search->baseEvaluationResult();
    const QString baseScore = search->baseEvaluationText().section(QLatin1Char('\n'), 2, 2);
    QElapsedTimer timer;
    timer.start();
    search->startSearch();
    const auto improvements = [&] { return search->liveRow().value(QStringLiteral("improvements")).toULongLong(); };
    if (speedBox)
        WaitFor([&] { return improvements() > 0u || search->attemptCount() >= kSpeedBoxAttempts; }, std::max(seconds, 240) * 1000);
    else
        WaitFor([&] { return improvements() > 0u; }, seconds * 1000);
    const double found = timer.elapsed() / 1000.0;
    const qulonglong count = improvements();
    // the best as History shows it (its first column: the target's value)
    const QVariantMap row = search->liveRow();
    // its History row while it runs: the search's current best, to copy and share
    bool runningRowOk = count == 0u;
    if (count > 0u) {
        HistoryModel &history = *tabs.history();
        // (History reads a search's restarts once it is shown and the search opened)
        history.setHistoryShown(true);
        history.setSearch(search->searchSessionDirectory());
        WaitFor([&] {
            return history.indexOf(search->searchSessionDirectory(), row.value(QStringLiteral("restart")).toLongLong()) >= 0;
        }, 5000);
        const int at = history.indexOf(search->searchSessionDirectory(), row.value(QStringLiteral("restart")).toLongLong());
        const QString inputs = at >= 0 ? history.inputsOf(at) : QString();
        runningRowOk = at >= 0 && history.get(at).value(QStringLiteral("running")).toBool() &&
                       history.runningTab(at) == tabs.indexOf(tab->id()) && !inputs.isEmpty() &&
                       inputs == search->bestInputsText();
        if (!runningRowOk) std::printf("FAIL the running row's inputs are not the current best (row %d)\n", at);
    }
    std::printf("     base: %s; best score: %s\n", qPrintable(baseScore),
                qPrintable(QString::number(row.value(QStringLiteral("score")).toDouble(), 'g', 12)));
    search->stopSearch();
    WaitFor([&] { return !search->running(); }, 20000);
    std::printf("%s %s: %s; %llu improvement(s) in %.1f s, %.0f attempts\n", count > 0u ? "ok  " : "FAIL",
                qPrintable(setup), qPrintable(placed), count, found, search->attemptCount());
    if (pointFixture) {
        // This preset minimizes distance. An improvement counter alone does
        // not prove the retained winner is closer to our independent point.
        bool goodBase = false, goodWinner = false;
        const auto &evaluated = evaluatedBase;
        const double startDistance = evaluated.value(QStringLiteral("score")).toDouble(&goodBase);
        const double winner = row.value(QStringLiteral("score")).toDouble(&goodWinner);
        std::printf("     point seed %u: %.9g -> %.9g m\n", pointSeed, startDistance, winner);
        if (!evaluated.value(QStringLiteral("eligible")).toBool() || !goodBase || !goodWinner ||
            !std::isfinite(startDistance) || !std::isfinite(winner) || winner < 0 || !(winner < startDistance))
            return 1;
    }
    return count > 0u && runningRowOk ? 0 : 1;
}
