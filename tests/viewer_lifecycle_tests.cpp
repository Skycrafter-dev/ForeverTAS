// What the race view's loads and processes leave behind, with the fake
// render module (fake_render_module.cpp) and no graphics card: maps loaded
// for a view that no longer wants them, a frame that finds no memory, and
// what is still busy when the app closes.
//   (no argument)   the In-game and Simplified views' loads
//   --close         the close: an export and a load running
//   --close-stuck   the close: an exporter that does not answer
//   --parent-dies   an exporter whose app is killed (Linux, Windows)
#include "viewer/eco_mode.h"
#include "viewer/flat_map.h"
#include "viewer/render_module_library.h"
#include "viewer/render_module_view.h"
#include "viewer/return_freed_memory.h"
#include "viewer/video_export_controller.h"
#include "viewer/video_export_process.h"
#include "viewer/viewer_shutdown.h"

#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QProcess>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#if defined(Q_OS_LINUX)
#include <csignal>
#endif

using namespace forevertas::viewer;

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
static void Run(int ms) { WaitFor([] { return false; }, ms); }

static int failures = 0;
static void Check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    std::fflush(stdout);
    if (!ok) ++failures;
}

static int Count(const char *what) {
    static const auto count = reinterpret_cast<int (*)(const char *)>(
            QLibrary::resolve(LoadedRenderModule().path, "ftrm_fake_count"));
    return count != nullptr ? count(what) : -1;
}

// (not ViewerIdle: on Windows the close does not wait for map loads)
static bool NoMapLoads() { return ViewerMapLoads() == 0; }

static QStringList ExportFolders(const QString &folder) {
    return QDir(folder).entryList({QStringLiteral(".forevertas-export-*")},
                                  QDir::Hidden | QDir::Dirs | QDir::NoDotAndDotDot);
}

static QJsonObject Request(const QString &output) {
    return {{QStringLiteral("packs"), QString()},         {QStringLiteral("cache"), QString()},
            {QStringLiteral("map"), QStringLiteral("x")}, {QStringLiteral("output"), output},
            {QStringLiteral("durationMs"), 1000},         {QStringLiteral("camera"), 1},
            {QStringLiteral("width"), 64},                {QStringLiteral("height"), 48},
            {QStringLiteral("framesPerSecond"), 30},      {QStringLiteral("controls"), QJsonArray{}}};
}

#if defined(__GLIBC__)
static long ResidentMb() {
    QFile status(QStringLiteral("/proc/self/status"));
    if (!status.open(QIODevice::ReadOnly)) return 0;
    for (const QByteArray &line : status.readAll().split('\n')) {
        if (line.startsWith("RssAnon:")) return line.simplified().split(' ').value(1).toLong() / 1024;
    }
    return 0;
}

// As a load's thread leaves it: about 100 MB freed between blocks still in
// use, which the C library keeps. The resident memory with it.
static long FreedBlocks() {
    static std::vector<std::unique_ptr<char[]>> kept;
    std::thread([] {
        std::vector<std::unique_ptr<char[]>> freed;
        for (int block = 0; block < 3200; ++block) {
            (block % 100 == 99 ? kept : freed).push_back(std::make_unique<char[]>(32768));   // (written: resident)
        }
    }).join();
    return ResidentMb();
}
#endif

static void Views() {
    QQuickWindow window;
    window.resize(320, 180);
    AssumeRenderModuleDeviceForTests(&window);
    EcoMode::Instance().setOn(false);
    auto view = std::make_unique<RenderModuleView>(window.contentItem());
    view->setSize(QSizeF(320, 180));
    view->setPacksDirectory(QStringLiteral("packs"));
    window.show();

    // A frame that finds no memory (the fake makes no image): the map stays,
    // only the image is tried again.
    view->setMapPath(QStringLiteral("a"));
    view->setActive(true);
    Check(WaitFor([] { return Count("images") >= 1 && Count("uploaded") == 1; }, 10000), "a map is loaded and drawn");
    Check(WaitFor([&] { return !view->loading() && view->status().contains(QStringLiteral("no device")); }, 5000) &&
                  !view->ready(),
          "a frame without memory says so");
    const int tried = Count("images");
    Check(WaitFor([&] { return Count("images") > tried; }, 8000), "the frame's image is tried again");
    Check(Count("created") == 1 && Count("live") == 1, "the map stays loaded, once");

    // No map any more while one loads: nothing is said to load.
    qputenv("FTRM_FAKE_PREPARE_MS", "700");
    view->setMapPath(QStringLiteral("slow b"));
    Check(WaitFor([&] { return view->loading() && Count("created") == 2; }, 5000), "another map loads");
    view->setMapPath(QString());
    Check(WaitFor([&] { return !view->loading() && view->status().isEmpty(); }, 400),
          "a tab without a map loads nothing, at once");
    Check(!NoMapLoads() && WaitFor(NoMapLoads, 5000), "the load given up ends");
    Run(50);
    Check(WaitFor([] { return Count("live") <= 1; }, 2000) && !view->loading() && view->status().isEmpty(),
          "and leaves nothing behind");
    // wanted again before the load for the map given up ended
    view->setMapPath(QStringLiteral("slow c"));
    Check(WaitFor([&] { return Count("created") == 3; }, 5000), "a third map loads");
    view->setMapPath(QString());
    Check(WaitFor([&] { return !view->loading(); }, 400), "given up");
    view->setMapPath(QStringLiteral("d"));
    Check(WaitFor([&] { return view->loading(); }, 400), "a map wanted again shows as loading");
    Check(WaitFor([&] { return !view->loading() && Count("created") == 4; }, 10000), "and is loaded after it");

    // Eco mode: a map whose view was left while it loaded is not kept.
    EcoMode::Instance().setOn(true);
    view->setMapPath(QStringLiteral("slow e"));
    Check(WaitFor([&] { return Count("created") == 5; }, 5000), "a map loads in eco mode");
    view->setActive(false);
    Check(WaitFor(NoMapLoads, 5000) && WaitFor([] { return Count("live") == 0; }, 2000),
          "left while it loaded: eco mode keeps no map");
    Check(!view->loading() && view->status().isEmpty(), "and nothing is said to load");
    view->setActive(true);
    Check(WaitFor([] { return Count("created") == 6; }, 5000), "shown again: loaded again");
    view->setActive(false);
    Check(WaitFor([] { return NoMapLoads() && Count("live") == 0; }, 5000), "and let go again");

    // Left right after the renderer took the map, before the view heard of
    // it: the map goes, and is loaded again when the view is shown again.
    {
        const int before = Count("uploaded");
        bool left = false;
        // (read there: the next frame lets the map go, maybe before the test looks again)
        int liveWhenLeft = -1;
        const auto leave = QObject::connect(&window, &QQuickWindow::afterRendering, &window, [&] {
            if (left || Count("uploaded") == before) return;
            left = true;
            view->setActive(false);
            liveWhenLeft = Count("live");
        }, Qt::DirectConnection);
        view->setMapPath(QStringLiteral("h"));
        view->setActive(true);
        Check(WaitFor([&] { return left; }, 10000) && liveWhenLeft == 1, "left as the renderer took the map");
        QObject::disconnect(leave);
        window.update();
        Check(WaitFor([] { return Count("live") == 0; }, 5000), "eco mode lets it go");
        Run(100);
        Check(!view->ready() && !view->loading() && view->status().isEmpty(), "and nothing is said about it");
        const int created = Count("created"), uploaded = Count("uploaded");
        view->setActive(true);
        Check(WaitFor([&] { return Count("uploaded") == uploaded + 1; }, 5000) && Count("created") == created + 1,
              "shown again: loaded and drawn again, once");
        view->setActive(false);
        window.update();
        Check(WaitFor([] { return NoMapLoads() && Count("live") == 0; }, 5000), "and let go once more");
    }
    EcoMode::Instance().setOn(false);
    view.reset();

    // Simplified: a slow load given up for a quick one still ends before its
    // view goes (its result goes to the view).
    {
        const int before = Count("flat");
        auto flat = std::make_unique<FlatMap>();
        flat->setPacksDirectory(QStringLiteral("packs"));
        flat->setMapPath(QStringLiteral("slow f"));
        flat->setActive(true);
        Check(WaitFor([&] { return flat->loading() && !NoMapLoads(); }, 2000), "a flat map loads");
        flat->setMapPath(QStringLiteral("g"));
        Check(WaitFor([&] { return Count("flat") == before + 1; }, 5000), "the next one is quicker");
        flat.reset();
        Check(Count("flat") == before + 2 && WaitFor(NoMapLoads, 200),
              "the view waited for the load it had given up");
    }
    // Simplified: the blocks that move are where they are at the race time.
    {
        auto flat = std::make_unique<FlatMap>();
        flat->setPacksDirectory(QStringLiteral("packs"));
        flat->setMapPath(QStringLiteral("moves"));
        flat->setRaceTimeMs(2000.0);
        flat->setActive(true);
        Check(WaitFor([&] { return flat->meshes().size() == 2; }, 5000), "a flat map with a block that moves");
        const auto motionOf = [&](int index) {
            return flat->meshes().value(index).toMap().value(QStringLiteral("motion")).value<QObject *>();
        };
        QObject *const motion = motionOf(1);
        Check(motionOf(0) == nullptr && motion != nullptr, "only the block's mesh moves");
        const auto x = [&] { return motion->property("position").value<QVector3D>().x(); };
        const QVector3D front = motion->property("rotation").value<QQuaternion>().rotatedVector(QVector3D(1, 0, 0));
        Check(x() == 2.0f && (front - QVector3D(0, 0, -1)).length() < 1.0e-5f, "it is at its place as it loads");
        flat->setRaceTimeMs(3500.0);
        Check(x() == 3.5f, "and moves with the race time");
        RecordedFrames frames;
        frames.clockKnown = true;
        frames.clockAtStartMs = 1000u;
        flat->setRecordedFrames(frames);
        Check(x() == 4.5f, "on the recording's clock");
    }
    // Simplified: the other cars are drawn on each side of the water, also with glass or roofs at other heights.
    {
        auto flat = std::make_unique<FlatMap>();
        flat->setPacksDirectory(QStringLiteral("packs"));
        flat->setKeptMapKeys({QStringLiteral("sea")});
        flat->setMapKey(QStringLiteral("sea"));
        flat->setMapPath(QStringLiteral("sea"));
        flat->setActive(true);
        Check(WaitFor([&] { return flat->meshes().size() == 1; }, 5000) && std::abs(flat->waterY() - 17.0) < 0.001,
              "the water's height is the sea's, not the roofs'");
        flat->setMapKey(QStringLiteral("roofs"));
        flat->setMapPath(QStringLiteral("roofs"));
        Check(WaitFor([&] { return !flat->loading() && flat->meshes().size() == 1 && std::isnan(flat->waterY()); }, 5000),
              "roofs alone have none");
        flat->setMapKey(QStringLiteral("sea"));
        flat->setMapPath(QStringLiteral("sea"));
        Check(WaitFor([&] { return std::abs(flat->waterY() - 17.0) < 0.001; }, 5000), "back on the sea's map, its height");
    }
#if defined(__GLIBC__)
    // Memory the loads freed goes back to the system once, after the last of
    // them: not while one still runs, and not when none follows.
    {
        Run(1500);   // (the loads above)
        const int before = FreedMemoryReturns();
        qputenv("FTRM_FAKE_PREPARE_MS", "2500");
        auto flat = std::make_unique<FlatMap>();
        flat->setPacksDirectory(QStringLiteral("packs"));
        flat->setMapPath(QStringLiteral("slow i"));
        flat->setActive(true);
        Check(WaitFor([&] { return !NoMapLoads(); }, 2000), "a slow map loads");
        flat->setMapPath(QStringLiteral("j"));
        const long used = FreedBlocks();
        Check(WaitFor(NoMapLoads, 5000) && FreedMemoryReturns() == before, "nothing is given back while it loads");
        Check(WaitFor([&] { return FreedMemoryReturns() == before + 1; }, 4000), "freed memory is given back after it");
        const long left = ResidentMb();
        std::printf("  resident: %ld MB, then %ld MB\n", used, left);
        Check(used - left > 60, "and the process is smaller");
        Run(1500);
        Check(FreedMemoryReturns() == before + 1, "once");
    }
#endif
    qunsetenv("FTRM_FAKE_PREPARE_MS");
}

static void Close(const QTemporaryDir &folder) {
    QQuickWindow window;
    window.resize(320, 180);
    AssumeRenderModuleDeviceForTests(&window);
    auto view = std::make_unique<RenderModuleView>(window.contentItem());
    view->setSize(QSizeF(320, 180));
    view->setPacksDirectory(QStringLiteral("packs"));
    window.show();
    Check(ViewerIdle() && ViewerPending().isEmpty(), "nothing busy at the start");

    // Ended by force: the exporter and its unfinished files go at once.
    qputenv("FTRM_FAKE", "");
    qputenv("FTRM_FAKE_FRAME_MS", "200");
    VideoExportController forced;
    Check(forced.launch(Request(folder.filePath(QStringLiteral("forced.mp4")))) &&
                  WaitFor([&] { return forced.progress() > 0.0; }, 15000) && !ViewerIdle(),
          "an export runs, and counts as busy");
    EndViewerProcesses();
    Check(!VideoExportController::AnyRunning() && ExportFolders(folder.path()).isEmpty(),
          "ended by force: no exporter, no unfinished files");

    // The close: asks the exporter to stop and waits for it and the load.
    VideoExportController exporter;
    const QString output = folder.filePath(QStringLiteral("closed.mp4"));
    qputenv("FTRM_FAKE_FRAME_MS", "50");
    Check(exporter.launch(Request(output)) && WaitFor([&] { return exporter.progress() > 0.0; }, 15000),
          "an export runs");
    qputenv("FTRM_FAKE_PREPARE_MS", "1000");
    view->setMapPath(QStringLiteral("slow"));
    view->setActive(true);
    Check(WaitFor([] { return Count("created") == 1; }, 5000), "a map loads");
    BeginViewerShutdown();
    Check(ViewerClosing() && !ViewerIdle() && ViewerPending().contains(QStringLiteral("video export")),
          "the close waits for the export");
    Check(WaitFor([] { return !VideoExportController::AnyRunning(); }, 6000), "the export stops for it");
    Check(!QFile::exists(output) && ExportFolders(folder.path()).isEmpty(), "and leaves no file");
#if defined(Q_OS_WIN)
    Check(ViewerIdle(), "but not for the map load: Windows ends the process without it");
    Check(WaitFor(NoMapLoads, 6000), "the map load ends");
#else
    Check(WaitFor([] { return ViewerIdle(); }, 6000) && NoMapLoads(), "then for the map load");
#endif
    Check(!exporter.launch(Request(output)), "no export starts while the app closes");
    view->setMapPath(QStringLiteral("other"));
    Run(200);
    Check(Count("created") == 1, "nor a map load");
}

// A stuck exporter: started before the close, deaf to it.
static void CloseStuck(const QTemporaryDir &folder) {
    const QString ready = folder.filePath(QStringLiteral("ready"));
    qputenv("FTRM_FAKE", "initializing");
    qputenv("FTRM_TEST_READY", QFile::encodeName(ready));
    VideoExportController exporter;
    Check(exporter.launch(Request(folder.filePath(QStringLiteral("stuck.mp4")))) &&
                  WaitFor([&] { return QFile::exists(ready); }, 5000),
          "an exporter that does not answer runs");
    QElapsedTimer clock;
    clock.start();
    BeginViewerShutdown();
    Check(WaitFor([] { return ViewerIdle(); }, 4500), "the close ends it after a moment");
    std::printf("  after %lld ms\n", static_cast<long long>(clock.elapsed()));
    Check(ExportFolders(folder.path()).isEmpty(), "and its unfinished files");
}

// The app killed outright: the process it started ends with it.
static void ParentDies() {
#if defined(Q_OS_LINUX) || defined(Q_OS_WIN)
    QProcess parent;
    parent.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--bound-parent")});
    qint64 child = 0;
    WaitFor([&] {
        child = QString::fromLatin1(parent.peek(64)).section(QLatin1Char('\n'), 0, 0).trimmed().toLongLong();
        return child != 0 && parent.peek(64).contains('\n');
    }, 10000);
    Check(child != 0, "a process that started another");
    if (child == 0) return;
#if defined(Q_OS_LINUX)
    const auto alive = [child] { return ::kill(static_cast<pid_t>(child), 0) == 0; };
    Check(alive(), "both run");
    parent.kill();
    parent.waitForFinished(5000);
    Check(WaitFor([&] { return !alive(); }, 5000), "the first killed, the second ends");
    if (alive()) ::kill(static_cast<pid_t>(child), SIGKILL);
#else
    parent.kill();
    parent.waitForFinished(5000);
    QProcess list;
    Check(WaitFor([&] {
        list.start(QStringLiteral("tasklist"), {QStringLiteral("/FI"), QStringLiteral("PID eq %1").arg(child)});
        list.waitForFinished(5000);
        return !list.readAll().contains(QByteArray::number(child));
    }, 8000), "the first killed, the second ends");
#endif
#endif
}

// A module older than the app (the fake one: no ftrm_set_map_world) draws the
// game's maps, and says so instead of drawing other ground for a map built as
// with TMUnlimiter.
static void OlderModule() {
    const RenderModuleLibrary &library = LoadedRenderModule();
    std::array<char, 1024> error{};
    FtrmModule *module = library.create("", "", error.data(), static_cast<int>(error.size()));
    Check(module != nullptr && library.setMapWorld == nullptr, "a module without TMUnlimiter maps");
    if (module == nullptr) return;
    Check(PrepareModuleMap(library, module, "older", FTRM_WORLD_GAME, {}, error.data(), static_cast<int>(error.size())),
          "it prepares the game's maps");
    Check(!PrepareModuleMap(library, module, "older", FTRM_WORLD_TMUNLIMITER, {}, error.data(), static_cast<int>(error.size())) &&
                  QString::fromUtf8(error.data()) == TMUnlimiterMapUnsupported(),
          "it refuses a TMUnlimiter map with a message");
    RecordedFrames frames;
    frames.clockKnown = true;
    frames.clockAtStartMs = 4000000000u;
    frames.clipStartDelays = QByteArray("\x00\x02\xff", 3);
    frames.ticksWithoutFrame = {-20, 10, 990};
    frames.ticksWithMoreFrames = {20, 20, 500};
    frames.bodyAsOnGround = true;
    frames.scriptDraws = {0, 65535};
    frames.scriptStart = {4000000000u, 0u, 7u};
    frames.startLine = 3;
    frames.countdownMs = 2510;
    frames.countdownKeys = {-2457, 1, 1, -2387, 1, 0};
    Check(!PrepareModuleMap(library, module, "older", FTRM_WORLD_GAME, frames, error.data(),
                            static_cast<int>(error.size())),
          "and a map whose blocks move");
    Check(RecordedFrames::FromJson(QJsonDocument::fromJson(QJsonDocument(frames.toJson()).toJson()).object()) == frames &&
                  RecordedFrames::FromJson({}).empty() && RecordedFrames().key().isEmpty() && !frames.key().isEmpty(),
          "the recording's frames survive the export's request");
    library.destroy(module);
}

int main(int argc, char **argv) {
    const QByteArray mode = argc >= 2 ? QByteArray(argv[1]) : QByteArray();
    if (argc == 3 && mode == kVideoExportArgument) {
        QGuiApplication exporter(argc, argv);
        return RunVideoExport(exporter.arguments().at(2));
    }
    qputenv("FOREVERTAS_RENDER_MODULE", FOREVERTAS_FAKE_RENDER_MODULE);
    qputenv("FOREVERTAS_NO_RACE_DRAWING_CHECK", "1");
    qputenv("QT_QUICK_BACKEND", "software");
    QGuiApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("ViewerLifecycle"));
    QStandardPaths::setTestModeEnabled(true);
    if (mode == "--sleep") {
        QTimer::singleShot(30000, &application, &QCoreApplication::quit);
        return application.exec();
    }
    if (mode == "--bound-parent") {
        QProcess child;
        StartBoundProcess(child, QCoreApplication::applicationFilePath(), {QStringLiteral("--sleep")});
        child.waitForStarted(5000);
        std::printf("%lld\n", static_cast<long long>(child.processId()));
        std::fflush(stdout);
        QTimer::singleShot(30000, &application, &QCoreApplication::quit);
        return application.exec();
    }
    QTemporaryDir folder;
    const bool made = folder.isValid() && LoadedRenderModule().loaded && Count("live") == 0;
    Check(made, "the fake module and a folder");
    if (!made) return 1;
    if (mode == "--close") Close(folder);
    else if (mode == "--close-stuck") CloseStuck(folder);
    else if (mode == "--parent-dies") ParentDies();
    else {
        Views();
        OlderModule();   // (after: Views counts the modules made)
    }
    std::printf("%s (%d failed)\n", failures ? "FAILED" : "ALL OK", failures);
    return failures ? 1 : 0;
}
