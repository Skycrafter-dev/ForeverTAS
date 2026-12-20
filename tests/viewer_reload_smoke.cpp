#include "viewer/race_viewer_controller.h"

#include <QGuiApplication>
#include <QTimer>

#include <iostream>

int main(int argc, char **argv) {
    if (argc != 4) {
        std::cerr << "usage: forevertas-viewer-reload <Packs> <first> <second>\n";
        return 2;
    }
    QGuiApplication application(argc, argv);
    forevertas::viewer::RaceViewerController viewer;
    const QString packs = QString::fromLocal8Bit(argv[1]);
    if (QString::fromLocal8Bit(argv[3]) == QStringLiteral("--parallel-same-map")) {
        forevertas::viewer::RaceViewerController second;
        const QString map = QString::fromLocal8Bit(argv[2]);
        QTimer poll; poll.setInterval(10);
        QObject::connect(&poll,&QTimer::timeout,[&]{
            if (!viewer.isMapLoaded(packs,map) || !second.isMapLoaded(packs,map)) return;
            if (!viewer.sharesStaticSceneWith(second)) {
                std::cerr << "parallel same-map tabs retained different physical scenes\n";
                application.exit(1); return;
            }
            std::cout << "two simultaneous native viewers share one physical scene\n";
            application.exit(0);
        });
        QTimer::singleShot(30000,&application,[&]{ std::cerr << "parallel load timed out\n"; application.exit(2); });
        // Both workers are dispatched before returning to the UI loop.
        viewer.loadMap(packs,map); second.loadMap(packs,map); poll.start();
        return application.exec();
    }
    const QString replays[]{
            QString::fromLocal8Bit(argv[2]),
            QString::fromLocal8Bit(argv[3]),
            QString::fromLocal8Bit(argv[2])};
    int completedLoads = 0;
    // Reloading the same map keeps search results, so the improvement
    // preview survives until a different map is loaded.
    bool improvementKept = true;
    bool loadInProgress = false;
    bool preservedSceneDuringReload = true;
    qint64 previousTriangleCount = 0;
    bool finished = false;
    int exitCode = 1;

    QObject::connect(
            &viewer,
            &forevertas::viewer::RaceViewerController::stateChanged,
            &application,
            [&]() {
                if (finished) return;
                if (viewer.loading()) {
                    loadInProgress = true;
                    if (completedLoads > 0) {
                        const bool preserved = viewer.loaded() &&
                                viewer.ellipsoidCount() > 0 &&
                                viewer.triangleCount() > 0;
                        preservedSceneDuringReload &= preserved;
                        if (!preserved) {
                            std::cerr
                                    << "scene changed while reload was pending: "
                                    << "loaded=" << viewer.loaded()
                                    << ", ellipsoids="
                                    << viewer.ellipsoidCount()
                                    << ", runs=" << viewer.runCount() << '\n';
                        }
                    }
                    return;
                }
                if (!loadInProgress || !viewer.loaded() ||
                    viewer.runCount() == 0) {
                    return;
                }
                loadInProgress = false;

                const bool sceneValid =
                        viewer.ellipsoidCount() > 0 && viewer.runCount() == 1 &&
                        viewer.tickCount() > 1 &&
                        viewer.durationMs() > 0 &&
                        viewer.selectedRunId() == QStringLiteral("preview") &&
                        viewer.trajectoryCount() == (improvementKept ? 2 : 1) &&
                        viewer.improvementCarCount() == (improvementKept ? 1 : 0) &&
                        viewer.triangleCount() > 0;
                if (!sceneValid) {
                    finished = true;
                    std::cerr << "viewer scene is incomplete after load "
                              << completedLoads + 1 << '\n';
                    application.quit();
                    return;
                }
                previousTriangleCount = viewer.triangleCount();

                ++completedLoads;
                if (completedLoads < 3) {
                    improvementKept &= replays[completedLoads] == replays[completedLoads - 1];
                    viewer.loadMap(packs, replays[completedLoads]);
                    // the published map stays until the new one is complete
                    preservedSceneDuringReload &=
                            viewer.loaded() &&
                            viewer.triangleCount() == previousTriangleCount;
                    return;
                }
                finished = true;
                exitCode = preservedSceneDuringReload ? 0 : 1;
                if (exitCode != 0) {
                    std::cerr << "an existing scene was torn down during reload\n";
                }
                application.quit();
            });

    QTimer::singleShot(180000, &application, [&]() {
        if (finished) return;
        finished = true;
        std::cerr << "replay reload timed out\n";
        application.quit();
    });
    std::vector<forevertas::SearchTimelineFrame> improvementFrames(3u);
    for (std::size_t index = 0u;
         index < improvementFrames.size();
         ++index) {
        improvementFrames[index].timeMs =
                static_cast<std::int64_t>(index * 10u);
        improvementFrames[index].positionX =
                static_cast<float>(index);
    }
    viewer.addSearchImprovement(
            packs,
            replays[0],
            improvementFrames,
            QStringLiteral("optimized-cpu"),
            1u,
            1u);
    application.exec();
    return exitCode;
}
