// A built-in setup (Search > Built-in setups) on a real map: applied to a
// tab on a replay's TAS like a pasted settings code, its map-specific part
// (a point, a box, a window near the run) placed from the base run, then
// searched on the CPU for a few seconds: it must find an improvement.
//
//   forevertas-built-in-setups-tests PACKS REPLAY SETUP_ID [SECONDS]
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
        std::fprintf(stderr, "usage: forevertas-built-in-setups-tests PACKS REPLAY SETUP_ID [SECONDS]\n");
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
    run.setPreviewInputScript(tab->tas()->baseScript());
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
        search->setSimulationHorizonMs(Ms(at + 1500));
        placed = QStringLiteral("a box on the run at %1 ms").arg(at);
    } else if (setup == QLatin1String("checkpoint-distance")) {
        search->setEvaluationTargetSetting(QStringLiteral("checkpointIndex"), QStringLiteral("1"));
        window(1500, 2000);
        steering(0, 1500);
        search->setSimulationHorizonMs(QStringLiteral("2000"));
        placed = QStringLiteral("checkpoint 1, judged 1.5 to 2 s");
    } else if (setup == QLatin1String("uberbug")) {
        // a point a little off the run
        search->setEvaluationTargetSetting(QStringLiteral("x"), QString::number(there.x() + 3.0));
        search->setEvaluationTargetSetting(QStringLiteral("y"), QString::number(there.y() + 1.0));
        search->setEvaluationTargetSetting(QStringLiteral("z"), QString::number(there.z() + 3.0));
        window(at - 300, at + 300);
        steering(at - 1500, at - 300);
        search->setSimulationHorizonMs(Ms(at + 300));
        placed = QStringLiteral("a point 3 m off the run at %1 ms").arg(at);
    } else if (setup == QLatin1String("nose-down")) {
        window(at - 300, at);
        steering(at - 1500, at - 300);
        search->setSimulationHorizonMs(Ms(at));
        placed = QStringLiteral("judged %1 to %2 ms").arg(at - 300).arg(at);
    } else {
        placed = QStringLiteral("nothing (anchored at the start)");
    }
    search->setSimulationBackendId(QStringLiteral("multi-threaded-cpu"));
    if (!search->canStart()) {
        std::printf("FAIL %s: the search can't start: %s\n", qPrintable(setup), qPrintable(search->validationMessage()));
        return 1;
    }
    // the base's own score, to compare
    search->evaluateBase();
    WaitFor([&] { return !search->evaluatingBase(); }, 30000);
    const QString baseScore = search->baseEvaluationText().section(QLatin1Char('\n'), 2, 2);
    QElapsedTimer timer;
    timer.start();
    search->startSearch();
    const auto improvements = [&] { return search->liveRow().value(QStringLiteral("improvements")).toULongLong(); };
    WaitFor([&] { return improvements() > 0u; }, seconds * 1000);
    const double found = timer.elapsed() / 1000.0;
    const qulonglong count = improvements();
    // the best as History shows it (its first column: the target's value)
    const QVariantMap row = search->liveRow();
    // its History row while it runs: the search's current best, to copy and share
    bool runningRowOk = count == 0u;
    if (count > 0u) {
        HistoryModel &history = *tabs.history();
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
    return count > 0u && runningRowOk ? 0 : 1;
}
