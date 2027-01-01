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
#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>
#include <functional>
#include <limits>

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

static QVariantMap ComparisonPose(const RaceViewerController &viewer) {
    for (const auto &pose : viewer.runPoses()) {
        const auto row = pose.toMap();
        if (row.value(QStringLiteral("id")).toString() == QStringLiteral("comparison")) return row;
    }
    return {};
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
    const double early = 1007.25, late = 3007.25;
    viewer.setPresentationTime(early);
    const auto earlyComparison = ComparisonPose(viewer);
    const auto earlyBasePosition = viewer.carPosition();
    const auto earlyBaseRotation = viewer.carRotation();
    viewer.setPresentationTime(late);
    const auto lateComparison = ComparisonPose(viewer);
    Check(earlyComparison.value("position") != lateComparison.value("position"),
          "sub-tick sampling fixture has two different comparison poses");

    auto samePose = [](const QVariantMap &a, const QVariantMap &b) {
        return a.value("position") == b.value("position") && a.value("rotation") == b.value("rotation");
    };
    viewer.setPresentationTime(early);
    const auto unshiftedSplits = viewer.previewSplitRows();
    unsigned poseChanges = 0u, timeChanges = 0u, timelineChanges = 0u, trajChanges = 0u;
    QObject observer;
    QObject::connect(&viewer, &RaceViewerController::poseChanged, &observer, [&] { ++poseChanges; });
    QObject::connect(&viewer, &RaceViewerController::timeChanged, &observer, [&] { ++timeChanges; });
    QObject::connect(&viewer, &RaceViewerController::timelineChanged, &observer, [&] { ++timelineChanges; });
    QObject::connect(&viewer, &RaceViewerController::trajectoriesChanged, &observer, [&] { ++trajChanges; });
    viewer.setComparisonOffsetMs(-2000);
    Check(viewer.comparisonOffsetMs() == -2000 && samePose(lateComparison, ComparisonPose(viewer)),
          "-2 seconds advances the comparison pose/rotation, including fractional milliseconds");
    Check(viewer.carPosition() == earlyBasePosition && viewer.carRotation() == earlyBaseRotation &&
                  viewer.presentationTimeMs() == early && viewer.durationMs() == baseDuration &&
                  viewer.previewSplitRows() == unshiftedSplits && poseChanges == 1u &&
                  timeChanges == 0u && timelineChanges == 0u && trajChanges == 0u,
          "changing offset does not move the selected car, seek, alter split timing or rebuild trajectories");

    viewer.setPresentationTime(early + 350.0);
    viewer.setComparisonOffsetMs(0);
    const auto slightlyLater = ComparisonPose(viewer);
    viewer.setPresentationTime(early);
    viewer.setComparisonOffsetMs(-350);
    Check(samePose(slightlyLater, ComparisonPose(viewer)), "-0.35 s advances the comparison ghost by 0.35 s");

    viewer.setPresentationTime(late);
    viewer.setComparisonOffsetMs(2000);
    Check(samePose(earlyComparison, ComparisonPose(viewer)), "+2 seconds delays the comparison ghost");
    viewer.setComparisonOffsetMs(std::numeric_limits<qint64>::max());
    Check(viewer.comparisonOffsetMs() == viewer.comparisonOffsetLimitMs(), "out-of-range offset is clamped");
    viewer.setComparisonOffsetMs(2000);
    viewer.setSelectedRunId(QStringLiteral("comparison"));
    viewer.setPresentationTime(early);
    Check(samePose(earlyComparison, ComparisonPose(viewer)) &&
                  viewer.carPosition() == earlyComparison.value("position").value<QVector3D>(),
          "watching the comparison itself still uses its recorded clock");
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
                  viewer.hasTrajectoryForRun(QStringLiteral("comparison")) && !viewer.comparisonName().isEmpty() &&
                  viewer.comparisonOffsetMs() == 2000,
          "reloading the map keeps the comparison car and its own offset");
    Check(viewer.selectedRunId() == QStringLiteral("comparison"), "watched before the reload, it is watched after it");
    // the inputs watched, another replay of the map opened: still the inputs
    Check(WaitFor([&] { return HasRun(viewer, QStringLiteral("preview")); }, 20000), "the inputs are simulated again");
    viewer.setSelectedRunId(QStringLiteral("preview"));
    QTemporaryDir folder;
    const QString other = folder.filePath(QStringLiteral("other.Replay.Gbx"));
    Check(QFile::copy(replay, other), "another replay of the map");
    viewer.loadMap(packs, other);
    Check(WaitFor([&] { return viewer.loaded() && !viewer.loading() && HasRun(viewer, QStringLiteral("preview")); }, 40000) &&
                  HasRun(viewer, QStringLiteral("comparison")) && viewer.selectedRunId() == QStringLiteral("preview") &&
                  viewer.durationMs() > 1000,
          "another replay of the map keeps the inputs' car watched, not the comparison car");
    viewer.loadComparison(replay);
    Check(WaitFor([&] { return !viewer.comparisonLoading(); }, 30000) && viewer.comparisonOffsetMs() == 0,
          "a newly loaded comparison starts at its recorded time");

    if (argc == 4) {
        viewer.loadComparison(QString::fromLocal8Bit(argv[3]));
        Check(WaitFor([&] { return !viewer.comparisonLoading(); }, 30000) &&
                      viewer.statusText().contains(QStringLiteral("another map")) &&
                      HasRun(viewer, QStringLiteral("comparison")),
              "a replay of another map is refused and the comparison car stays");
    }
    viewer.setComparisonOffsetMs(300);
    viewer.removeComparison();
    viewer.setComparisonOffsetMs(-2000);
    Check(!HasRun(viewer, QStringLiteral("comparison")) && !viewer.hasTrajectoryForRun(QStringLiteral("comparison")) &&
                  viewer.comparisonName().isEmpty() && viewer.comparisonOffsetMs() == 0,
          "Remove drops the comparison car and its trajectory");
    std::printf("%s\n", failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}
