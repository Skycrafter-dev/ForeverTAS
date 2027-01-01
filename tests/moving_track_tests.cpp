// The race view of a map whose blocks move (TMUnlimiter 2.0): the moving
// parts are apart from the rest of the map and follow the race time shown,
// and as the race ends the car is at the finish line that came to it.
//   <Packs> <replay whose finish moves>
#include "app/app_settings.h"
#include "app/input_preview_binding.h"
#include "app/search_controller.h"
#include "mutations/replay_input_script.h"
#include "viewer/moving_blocks.h"
#include "viewer/race_viewer_controller.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QGuiApplication>
#include <QQuick3DGeometry>
#include <QTimer>

#include <cstdio>
#include <functional>

using forevertas::viewer::MovingBlockPlace;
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
        std::fprintf(stderr, "usage: forevertas-moving-track-tests <Packs> <replay>\n");
        return 2;
    }
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("MovingTrackTests"));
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

    const QVariantList parts = viewer.movingTrackParts();
    Check(!parts.isEmpty(), "the map has moving parts");
    if (parts.isEmpty()) return 1;
    bool drawn = true, moves = false;
    const qint64 end = viewer.durationMs();
    for (const QVariant &value : parts) {
        const QVariantMap part = value.toMap();
        const auto *filled = part.value(QStringLiteral("filled")).value<QQuick3DGeometry *>();
        const auto *wire = part.value(QStringLiteral("wire")).value<QQuick3DGeometry *>();
        const auto *place = part.value(QStringLiteral("place")).value<MovingBlockPlace *>();
        drawn = drawn && filled != nullptr && !filled->vertexData().isEmpty() && wire != nullptr &&
                !wire->vertexData().isEmpty() && place != nullptr;
        if (place == nullptr) continue;
        viewer.setTimeMs(0);
        const QVector3D first = place->position();
        viewer.setTimeMs(end);
        moves = moves || (place->position() - first).length() > 1.0f;
        viewer.setTimeMs(0);
        drawn = drawn && place->position() == first;
    }
    Check(drawn, "each has its faces, its lines and one place at one time");
    Check(moves, "they are elsewhere at the race's end");

    viewer.setTimeMs(end);
    const QVector3D car = viewer.carPosition();
    const QQuaternion turn = viewer.carRotation();
    const QString finish = QStringLiteral("finish");
    const double there = viewer.distanceToTrigger(finish, -1, car, turn);
    viewer.setTimeMs(0);
    const double atStart = viewer.distanceToTrigger(finish, -1, car, turn);
    std::printf("  the run is %lld ms; its last place is %.3f m from the finish then, %.3f m from where the finish is at 0\n",
                static_cast<long long>(end), there, atStart);
    Check(there < 1.0 && atStart > 5.0, "the finish line came to the car");
    return failures == 0 ? 0 : 1;
}
