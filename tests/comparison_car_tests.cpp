// The comparison car: another replay's run on the loaded map, shown beside
// the runs. Played from the base replay itself it follows the base inputs'
// run exactly; it is watched, not driven; a reload of its map keeps it; a
// replay of another map is refused (with a third argument); Remove drops it.
#include "app/app_settings.h"
#include "app/input_preview_binding.h"
#include "app/search_controller.h"
#include "mutations/replay_input_script.h"
#include "viewer/race_viewer_controller.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QTimer>

#include <cstdio>
#include <functional>

using forevertas::viewer::RaceViewerController;

static bool WaitFor(const std::function<bool()> &done, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeoutMs) return false;
        QEventLoop loop;
        QTimer::singleShot(5, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return true;
}

static int failures = 0;
static void Check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

static bool HasRun(const RaceViewerController &viewer, const QString &id) {
    for (const QVariant &run : viewer.runOptions())
        if (run.toMap().value(QStringLiteral("id")).toString() == id) return true;
    return false;
}

int main(int argc, char **argv) {
    if (argc != 3 && argc != 4) {
        std::fprintf(stderr, "usage: forevertas-comparison-car-tests <Packs> <replay> [replay of another map]\n");
        return 2;
    }
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("ComparisonCarTests"));
    forevertas::app::AppSettings::Instance().clear();
    const QString packs = QString::fromLocal8Bit(argv[1]);
    const QString replay = QString::fromLocal8Bit(argv[2]);
    forevertas::app::SearchController controller;
    RaceViewerController viewer;
    forevertas::app::BindInputPreview(controller, viewer);
    controller.setPreviewExtentMs(QStringLiteral("600000"));
    controller.setBaseInputScript(QString::fromStdString(forevertas::ExtractReplayInputScript(argv[1], argv[2])));
    viewer.loadMap(packs, replay);
    if (!WaitFor([&] { return viewer.loaded() && !viewer.loading() &&
                              viewer.hasTrajectoryForRun(QStringLiteral("preview")); }, 40000)) {
        std::fprintf(stderr, "the map did not load\n");
        return 1;
    }
    viewer.setSelectedRunId(QStringLiteral("preview"));
    const qint64 baseDuration = viewer.durationMs();

    viewer.loadComparison(replay);
    Check(WaitFor([&] { return !viewer.comparisonLoading(); }, 30000) &&
                  viewer.comparisonName().startsWith(QStringLiteral("Comparison: ")) &&
                  HasRun(viewer, QStringLiteral("comparison")) &&
                  viewer.hasTrajectoryForRun(QStringLiteral("comparison")),
          "the replay's run is added as the comparison car with its trajectory");
    Check(viewer.selectedRunId() == QStringLiteral("preview"), "adding it keeps the selected run");
    // the same inputs on the same map: the same car at every moment
    float largest = 0.0f;
    QVector3D baseAt, comparisonAt;
    for (qint64 time = 0; time <= baseDuration; time += 250) {
        viewer.setSelectedRunId(QStringLiteral("preview"));
        viewer.setTimeMs(time);
        const QVector3D base = viewer.carPosition();
        QVector3D other;
        for (const QVariant &pose : viewer.runPoses())
            if (pose.toMap().value(QStringLiteral("id")).toString() == QStringLiteral("comparison"))
                other = pose.toMap().value(QStringLiteral("position")).value<QVector3D>();
        if (qEnvironmentVariableIsSet("FTAS_GAPS"))
            std::printf("  t=%lld gap %.4f base (%.1f %.1f %.1f) other (%.1f %.1f %.1f)\n", static_cast<long long>(time),
                        static_cast<double>((base - other).length()), base.x(), base.y(), base.z(), other.x(), other.y(), other.z());
        if ((base - other).length() >= largest) {
            largest = (base - other).length();
            baseAt = base;
            comparisonAt = other;
        }
    }
    std::printf("  base run %lld ms; largest gap to the comparison car %.6f m\n",
                static_cast<long long>(baseDuration), static_cast<double>(largest));
    Check(baseDuration > 1000 && largest < 1e-3f, "the comparison car follows the base run's race exactly");
    viewer.setSelectedRunId(QStringLiteral("comparison"));
    Check(viewer.durationMs() > 1000 && viewer.selectedRunColorIndex() == 9,
          "the comparison car can be watched, in its own colour");
    viewer.setCurrentTick(100);
    viewer.play();
    viewer.setManualInput(QStringLiteral("left"), true);
    viewer.setManualInput(QStringLiteral("left"), false);
    Check(!viewer.manualDriving(), "a driving key does not take over the comparison car");
    viewer.pause();

    // reloading its map keeps it
    viewer.loadMap(packs, replay);
    Check(WaitFor([&] { return viewer.loaded() && !viewer.loading(); }, 40000) &&
                  HasRun(viewer, QStringLiteral("comparison")) &&
                  viewer.hasTrajectoryForRun(QStringLiteral("comparison")) && !viewer.comparisonName().isEmpty(),
          "reloading the map keeps the comparison car");

    if (argc == 4) {
        viewer.loadComparison(QString::fromLocal8Bit(argv[3]));
        Check(WaitFor([&] { return !viewer.comparisonLoading(); }, 30000) &&
                      viewer.statusText().contains(QStringLiteral("another map")) &&
                      HasRun(viewer, QStringLiteral("comparison")),
              "a replay of another map is refused and the comparison car stays");
    }
    viewer.removeComparison();
    Check(!HasRun(viewer, QStringLiteral("comparison")) && !viewer.hasTrajectoryForRun(QStringLiteral("comparison")) &&
                  viewer.comparisonName().isEmpty(),
          "Remove drops the comparison car and its trajectory");
    std::printf("%s\n", failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}
