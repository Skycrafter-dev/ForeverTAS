// What a map load leaves in the race view: a map's look apart from its race
// (MapLookKey), savestates that stay with their map, the loaded map going on
// when the next one cannot be read, and the moment looked at kept while the
// inputs' race is simulated again.
#include "app/app_settings.h"
#include "viewer/map_identity.h"
#include "viewer/race_viewer_controller.h"

#include <forevervalidator/experimental/challenge_content.h>

#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <functional>

namespace fvx = forevervalidator::experimental;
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
    std::fflush(stdout);
    if (!ok) ++failures;
}

static QByteArray Challenge(const fvx::ChallengeContent &content) {
    const forevervalidator::AssetBytes bytes = fvx::WriteChallengeGbx(content);
    return {reinterpret_cast<const char *>(bytes.data()), static_cast<qsizetype>(bytes.size())};
}

static QString LookOf(const QString &mapKey, const QByteArray &file) {
    return forevertas::viewer::MapLookKey(
            mapKey, {reinterpret_cast<const std::byte *>(file.constData()), static_cast<std::size_t>(file.size())});
}

static QString Write(const QTemporaryDir &folder, const QString &name, const QByteArray &bytes) {
    QFile file(folder.filePath(name));
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) return {};
    return file.fileName();
}

static int SavedStates(const RaceViewerController &viewer) {
    int saved = 0;
    for (const QVariant &state : viewer.savestates())
        if (state.toMap().value(QStringLiteral("saved")).toBool()) ++saved;
    return saved;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: forevertas-map-change-tests <Packs> <replay>\n");
        return 2;
    }
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("MapChangeTests"));
    forevertas::app::AppSettings::Instance().clear();
    const QString packs = QString::fromLocal8Bit(argv[1]);
    const QString replay = QString::fromLocal8Bit(argv[2]);
    QTemporaryDir folder;
    QFile replayFile(replay);
    if (!folder.isValid() || !replayFile.open(QIODevice::ReadOnly)) {
        std::fprintf(stderr, "no replay or no temporary folder\n");
        return 1;
    }
    const QByteArray replayBytes = replayFile.readAll();
    const auto content = fvx::ReadScenarioContent(
            {reinterpret_cast<const std::byte *>(replayBytes.constData()), static_cast<std::size_t>(replayBytes.size())});
    if (!content) {
        std::fprintf(stderr, "the replay's map content cannot be read\n");
        return 1;
    }

    // The look: the same for a map and a replay of it, another for another
    // mood or a map saved anew; a file it cannot describe stands for itself.
    const fvx::ChallengeContent map = content.Value().challenge;
    fvx::ChallengeContent mood = map;
    const std::string from = mood.decoration.id.find("Day") != std::string::npos ? "Day" : "";
    if (!from.empty()) mood.decoration.id.replace(mood.decoration.id.find(from), from.size(), "Night");
    else mood.decoration.id = "Day";
    std::printf("  mood %s, then %s\n", map.decoration.id.c_str(), mood.decoration.id.c_str());
    fvx::ChallengeContent savedAnew = map;
    savedAnew.map.id += "x";
    const QString key = QStringLiteral("map-sha256:test");
    const QString look = LookOf(key, replayBytes);
    Check(!look.isEmpty() && look == LookOf(key, Challenge(map)), "a map and a replay of it look the same");
    Check(look != LookOf(key, Challenge(mood)), "another mood is another look");
    Check(look != LookOf(key, Challenge(savedAnew)), "a map saved anew is another look");
    Check(look != LookOf(QStringLiteral("map-sha256:other"), replayBytes), "another race is another look");
    Check(LookOf(key, "no map") == LookOf(key, "no map") && LookOf(key, "no map") != LookOf(key, "nor this"),
          "a file it cannot read stands for itself");

    RaceViewerController viewer;
    const auto shown = [&viewer] {
        return viewer.loaded() && !viewer.loading() && viewer.hasTrajectoryForRun(QStringLiteral("preview")) &&
               viewer.selectedRunId() == QStringLiteral("preview") && viewer.durationMs() >= 5000;
    };
    viewer.setSimulationHorizonMs(6000);
    viewer.setPreviewInputScript(QStringLiteral("0.00 press up"));
    viewer.loadMap(packs, replay);
    if (!WaitFor(shown, 40000)) {
        std::fprintf(stderr, "the map did not load: %s\n", qPrintable(viewer.statusText()));
        return 1;
    }
    const QString firstKey = viewer.loadedMapKey(), firstLook = viewer.loadedLookKey();
    Check(firstLook == LookOf(firstKey, replayBytes), "the loaded map gives its look");

    // Savestates: kept by a replay of the same map, gone with another map.
    viewer.setTimeMs(2000);
    viewer.saveState(0);
    Check(SavedStates(viewer) == 1, "a state is saved");
    const QString copy = Write(folder, QStringLiteral("copy.Replay.Gbx"), replayBytes);
    viewer.loadMap(packs, copy);
    Check(WaitFor(shown, 30000) && viewer.loadedMapKey() == firstKey && viewer.loadedLookKey() == firstLook,
          "another file of the same map keeps its key and its look");
    Check(SavedStates(viewer) == 1, "the state stays on its map");
    fvx::ChallengeContent laps = map;
    laps.isLapRace = true;
    laps.lapCount = 7u;
    int changes = 0;
    QObject::connect(&viewer, &RaceViewerController::savestatesChanged, &viewer, [&changes] { ++changes; });
    viewer.loadMap(packs, Write(folder, QStringLiteral("laps.Challenge.Gbx"), Challenge(laps)));
    Check(WaitFor(shown, 30000) && viewer.loadedMapKey() != firstKey, "another map loads");
    Check(SavedStates(viewer) == 0 && viewer.savestates().size() == viewer.savestateCount() && changes == 1,
          "the states of the map before are gone, their slots stay");
    viewer.loadState(0);
    Check(!viewer.manualDriving() && viewer.selectedRunId() == QStringLiteral("preview"),
          "the emptied slot does nothing");

    // Another mood of the same race: the same map key, another look.
    viewer.loadMap(packs, Write(folder, QStringLiteral("mood.Challenge.Gbx"), Challenge(mood)));
    if (WaitFor([&] { return !viewer.loading(); }, 30000) && viewer.loadedMapKey() == firstKey) {
        Check(viewer.loadedLookKey() != firstLook, "the same race in another mood is loaded with its own look");
    } else {
        std::printf("  (this mood is not in the packs or changes the race: %s)\n", qPrintable(viewer.statusText()));
    }

    // The next map cannot be read: the one loading meanwhile goes on whole.
    viewer.loadMap(packs, replay);
    viewer.loadMap(packs, folder.filePath(QStringLiteral("gone.Replay.Gbx")));
    Check(WaitFor([&] { return !viewer.loading(); }, 30000) && viewer.loaded() &&
                  viewer.loadedMapKey() == firstKey,
          "a missing map queued behind a load leaves that load's map");
    Check(WaitFor(shown, 20000), "and its inputs' car");

    // Editing the inputs of a long race: the moment looked at stays, though
    // the race so far ends before it while it is simulated again.
    viewer.setSimulationHorizonMs(1200000);
    const bool simulated = WaitFor([&] { return viewer.durationMs() >= 1200000; }, 40000);
    Check(simulated, "a long race is simulated");
    if (simulated) {
        const auto edit = [&](const QString &script) {
            qint64 shortest = viewer.durationMs();
            const auto watch = QObject::connect(&viewer, &RaceViewerController::timelineChanged, &viewer, [&] {
                shortest = std::min(shortest, viewer.durationMs());
            });
            viewer.setPreviewInputScript(script);
            const bool done = WaitFor([&] { return viewer.localSettledInputPreviewSerial(script, false).has_value(); },
                                      40000);
            QObject::disconnect(watch);
            std::printf("  the race so far was as short as %lld ms\n", static_cast<long long>(shortest));
            return done;
        };
        viewer.setTimeMs(1100000);
        Check(edit(QStringLiteral("0.00 press up\n1.00 press left")) && viewer.timeMs() == 1100000,
              "the moment looked at is back once the race is whole");
        // moved meanwhile: stays where it was put
        bool moved = false;
        const auto move = QObject::connect(&viewer, &RaceViewerController::timelineChanged, &viewer, [&] {
            if (moved || viewer.durationMs() >= 1200000) return;
            moved = true;
            QTimer::singleShot(0, &viewer, [&viewer] { viewer.setTimeMs(500); });
        });
        Check(edit(QStringLiteral("0.00 press up\n2.00 press right")) &&
                      viewer.timeMs() == (moved ? 500 : 1100000),
              "a moment gone to meanwhile is kept");
        QObject::disconnect(move);
        // playing: goes on from there, not from the start
        viewer.setTimeMs(1100000);
        viewer.play();
        Check(edit(QStringLiteral("0.00 press up\n3.00 press left")) && viewer.playing() && viewer.timeMs() >= 1100000,
              "playback goes on from the moment it was at");
        viewer.pause();
    }
    std::printf("%s (%d failed)\n", failures ? "FAILED" : "ALL OK", failures);
    return failures ? 1 : 0;
}
