// The race view of a map that puts another car in place of the race's
// (TMUnlimiter 2.0): its shapes, its engine and what is measured from it
// change with the run.
//   <Packs> <replay that ends in another car>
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

int main(int argc, char **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: forevertas-other-car-tests <Packs> <replay>\n");
        return 2;
    }
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("OtherCarTests"));
    forevertas::app::AppSettings::Instance().clear();
    forevertas::app::SearchController controller;
    RaceViewerController viewer;
    forevertas::app::BindInputPreview(controller, viewer);
    controller.setPreviewExtentMs(QStringLiteral("600000"));
    controller.setBaseInputScript(QString::fromStdString(forevertas::ExtractReplayInputScript(argv[1], argv[2])));
    viewer.loadMap(QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
    if (!WaitFor([&] { return viewer.loaded() && !viewer.loading() &&
                              viewer.hasTrajectoryForRun(QStringLiteral("preview")); }, 40000)) {
        std::fprintf(stderr, "the map did not load\n");
        return 1;
    }
    viewer.setSelectedRunId(QStringLiteral("preview"));
    // (the preview arrives in parts)
    WaitFor([&] {
        viewer.setTimeMs(viewer.durationMs());
        return viewer.distanceToTrigger(QStringLiteral("finish"), -1, viewer.carPosition(), viewer.carRotation()) < 1.0;
    }, 15000);

    const auto shapes = [&](int car) { return viewer.cars().value(car).toList(); };
    const auto wheels = [&](int car) {
        int count = 0;
        for (const QVariant &shape : shapes(car)) count += shape.toMap().value(QStringLiteral("wheel")).toInt() >= 0;
        return count;
    };
    Check(viewer.cars().size() == 2 && shapes(0).size() == 8 && shapes(1).size() == 7,
          "the race's Stadium car and the snow car, each with its shapes");
    Check(wheels(0) == 4 && wheels(1) == 4, "both have four wheels");

    viewer.setTimeMs(0);
    Check(viewer.carNumber() == 0, "the race starts in its own car");
    const qint64 end = viewer.durationMs();
    viewer.setTimeMs(end);
    Check(viewer.carNumber() == 1, "it ends in the other one");
    int poseCar = -1;
    for (const QVariant &pose : viewer.runPoses()) poseCar = pose.toMap().value(QStringLiteral("carNumber")).toInt();
    Check(poseCar == 1, "the run is drawn as that car");
    Check(viewer.carRevs() > 0 && viewer.carRevsShare() > 0.0 && viewer.carRevsShare() <= 1.0,
          "its engine speed is a share of its own maximum");
    const double finish = viewer.distanceToTrigger(QStringLiteral("finish"), -1, viewer.carPosition(),
                                                   viewer.carRotation());
    std::printf("  the run is %lld ms; its last place is %.3f m from the finish\n", static_cast<long long>(end), finish);
    Check(finish < 1.0, "the other car is at the finish");
    return failures == 0 ? 0 : 1;
}
