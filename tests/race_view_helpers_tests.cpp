// The race view shows none of the blocks' helpers (what only the map editor
// shows of a block, such as a checkpoint's arrow and frame): the game draws
// none of them.
//   <Packs> <replay of a map with checkpoints>
#include "viewer/race_viewer_controller.h"

#include <forevervalidator/experimental/physics_sandbox.h>
#include <forevervalidator/native.h>

#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QQuick3DGeometry>
#include <QTimer>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <utility>

namespace fv = forevervalidator;
namespace fvx = forevervalidator::experimental;

int main(int argc, char **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: forevertas-race-view-helpers-tests <Packs> <replay>\n");
        return 2;
    }
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("RaceViewHelpersTests"));

    QFile file(QString::fromLocal8Bit(argv[2]));
    if (!file.open(QIODevice::ReadOnly)) return 2;
    const QByteArray bytes = file.readAll();
    auto packs = fv::OpenInstalledPackDirectory(argv[1]);
    if (!packs) return 2;
    auto sandbox = fvx::CreatePhysicsSandbox(std::move(packs).Value(), {});
    if (!sandbox) return 2;
    const auto loaded = sandbox.Value().LoadReplay(
            {reinterpret_cast<const std::byte *>(bytes.constData()), static_cast<std::size_t>(bytes.size())},
            fv::ReplayIdentity{argv[2]});
    if (!loaded) return 2;
    const auto scene = sandbox.Value().ReadScene();
    if (!scene) return 2;
    const auto &all = scene.Value().collisionTriangles;
    const auto helpers = std::count_if(all.begin(), all.end(), [](const auto &triangle) { return triangle.helper; });
    const auto moving = std::count_if(all.begin(), all.end(), [](const auto &triangle) {
        return !triangle.helper && triangle.blockMotion >= 0;
    });
    const auto shown = static_cast<std::ptrdiff_t>(all.size()) - helpers;

    forevertas::viewer::RaceViewerController viewer;
    viewer.loadMap(QString::fromLocal8Bit(argv[1]), QString::fromLocal8Bit(argv[2]));
    QElapsedTimer timer;
    timer.start();
    while (!(viewer.loaded() && !viewer.loading())) {
        if (timer.elapsed() > 40000) {
            std::fprintf(stderr, "the map did not load\n");
            return 1;
        }
        QEventLoop loop;
        QTimer::singleShot(5, &loop, &QEventLoop::quit);
        loop.exec();
    }
    const QQuick3DGeometry *const track = viewer.trackFilledGeometry();
    const auto drawn = static_cast<std::ptrdiff_t>(track->vertexData().size() / (3 * track->stride()));
    std::printf("%zu triangles, %td of helpers, %td of moving blocks; drawn: %td, counted: %lld\n", all.size(),
                helpers, moving, drawn, static_cast<long long>(viewer.triangleCount()));
    if (helpers == 0) {
        std::fprintf(stderr, "FAIL: this map has no helpers to test with\n");
        return 1;
    }
    if (drawn != shown - moving || viewer.triangleCount() != shown) {
        std::fprintf(stderr, "FAIL: the race view shows %td triangles, not the %td without helpers\n", drawn,
                     shown - moving);
        return 1;
    }
    return 0;
}
