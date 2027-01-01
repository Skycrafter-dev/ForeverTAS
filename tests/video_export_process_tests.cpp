// The video export in its own process (video_export_process.h), with the
// fake render module (fake_render_module.cpp): a finished export is saved; a
// crash after the file is whole still saves it; a crash before that, or a
// stop, does not, and the app (this process) goes on.
#include "viewer/eco_mode.h"
#include "viewer/module_run_preview.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/render_module_library.h"
#include "viewer/video_export_controller.h"
#include "viewer/video_export_process.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>

#include <functional>
#include <iostream>
#include <string>
#include <utility>

namespace {

bool WaitUntil(const std::function<bool()> &condition, int milliseconds) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > milliseconds) return false;
        QEventLoop loop;
        QTimer::singleShot(20, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return true;
}

bool Check(bool condition, const std::string &message) {
    if (!condition) std::cerr << "FAIL: " << message << '\n';
    return condition;
}

QJsonObject Request(const QString &output) {
    return {{QStringLiteral("packs"), QString()},         {QStringLiteral("cache"), QString()},
            {QStringLiteral("map"), QStringLiteral("x")}, {QStringLiteral("output"), output},
            {QStringLiteral("durationMs"), 1000},         {QStringLiteral("camera"), 1},
            {QStringLiteral("width"), 64},                {QStringLiteral("height"), 48},
            {QStringLiteral("framesPerSecond"), 30},      {QStringLiteral("controls"), QJsonArray{}}};
}

// One export with FTRM_FAKE=ending; stopAt > 0 stops it at that progress.
bool Export(const QTemporaryDir &folder, const char *ending, bool expectSaved, double stopAt = 0.0) {
    qputenv("FTRM_FAKE", ending);
    qputenv("FTRM_FAKE_FRAME_MS", stopAt > 0.0 ? "40" : "2");
    const QString output = folder.filePath(QStringLiteral("run-%1%2.mp4").arg(QString::fromLatin1(ending),
                                       stopAt > 0.0 ? QStringLiteral("-stopped") : QString()));
    forevertas::viewer::VideoExportController exporter;
    if (!Check(exporter.launch(Request(output)), std::string("no start: ") + ending)) return false;
    bool okay = true;
    if (stopAt > 0.0) {
        okay &= Check(WaitUntil([&] { return exporter.progress() >= stopAt; }, 20000), "no progress before Stop");
        exporter.abort();
    }
    okay &= Check(WaitUntil([&] { return !exporter.running(); }, 20000), std::string("never finished: ") + ending);
    const bool saved = exporter.finishedPath() == output;
    okay &= Check(saved == expectSaved, std::string(ending) + ": saved " + (saved ? "yes" : "no") + ", status " +
                                                exporter.status().toStdString());
    if (stopAt > 0.0) {
        okay &= Check(exporter.status() == QStringLiteral("Stopped.") && !QFile::exists(output),
                      "a stopped export left its file or said something else: " + exporter.status().toStdString());
    } else if (!expectSaved) {
        okay &= Check(exporter.status().contains(QStringLiteral("stopped unexpectedly")),
                      "a crashed export did not say so: " + exporter.status().toStdString());
    }
    return okay;
}

// A computer without a usable Vulkan device: the status says so in plain words, not the module's.
bool NoVulkanDevice(const QTemporaryDir &folder) {
    qputenv("FTRM_FAKE", "no-vulkan");
    const QString output = folder.filePath(QStringLiteral("run-no-vulkan.mp4"));
    forevertas::viewer::VideoExportController exporter;
    bool okay = Check(exporter.launch(Request(output)), "no start: no-vulkan");
    okay &= Check(WaitUntil([&] { return !exporter.running(); }, 20000), "never finished: no-vulkan");
    okay &= Check(exporter.status() == QStringLiteral("Video export needs Vulkan, which could not start on this computer."),
                  "without Vulkan it said: " + exporter.status().toStdString());
    okay &= Check(!QFile::exists(output), "without Vulkan a file was left");
    qunsetenv("FTRM_FAKE");
    return okay;
}

// While it draws, the status says how fast and how long it still takes.
bool StopsDuringSetup(const QTemporaryDir &folder) {
    const auto dst = folder.filePath(QStringLiteral("keep.mp4"));
    const auto ready = folder.filePath(QStringLiteral("ready"));
    { QFile f(dst); if (!f.open(QIODevice::WriteOnly) || f.write("previous finished export")!=24) return false; }
    qputenv("FTRM_FAKE","initializing"); qputenv("FTRM_TEST_READY",QFile::encodeName(ready));
    forevertas::viewer::VideoExportController exporter;
    if (!exporter.launch(Request(dst)) || !WaitUntil([&]{return QFile::exists(ready);},4000)) return false;
    exporter.abort();
    const bool stopped = WaitUntil([&]{
        if (exporter.property("canForceStop").toBool())
            QMetaObject::invokeMethod(&exporter,"forceStop",Qt::DirectConnection);
        return !exporter.running();
    },2500);
    QFile good(dst);
    const bool kept = good.open(QIODevice::ReadOnly) && good.readAll()=="previous finished export";
    const bool cleaned = QDir(folder.path()).entryList({QStringLiteral(".forevertas-export-*")},
            QDir::Hidden|QDir::Dirs|QDir::NoDotAndDotDot).isEmpty();
    const bool a=Check(stopped,"Stop did not end stalled setup without a frame callback");
    const bool b=Check(kept,"cancellation overwrote an existing finished export");
    const bool c=Check(cleaned,"stopped export left its private staging directory");
    return a && b && c;
}

bool LastPathOnly(const QTemporaryDir &folder) {
    forevertas::viewer::VideoExportController exporter;
    const auto first=folder.filePath(QStringLiteral("first.mp4")), next=folder.filePath(QStringLiteral("next.mp4"));
    qputenv("FTRM_FAKE",""); qputenv("FTRM_FAKE_FRAME_MS","2");
    if (!exporter.launch(Request(first)) || !WaitUntil([&]{return !exporter.running();},10000) ||
        exporter.finishedPath()!=first) return false;
    qputenv("FTRM_FAKE_FRAME_MS","40");
    if (!exporter.launch(Request(next))) return false;
    const bool whileRunning=exporter.finishedPath().isEmpty(); exporter.abort();
    const bool finished=WaitUntil([&]{return !exporter.running();},10000);
    return Check(whileRunning && finished && exporter.finishedPath().isEmpty() && QFile::exists(first),
                 "Show file retained the previous job's path when the next job was stopped");
}

// Export on a file that exists asks first, and replaces it only when told to.
bool AsksBeforeReplacing(const QTemporaryDir &folder) {
    forevertas::viewer::VideoExportController exporter;
    const QString first = folder.filePath(QStringLiteral("asked.mp4"));
    qputenv("FTRM_FAKE", "");
    qputenv("FTRM_FAKE_FRAME_MS", "2");
    if (!Check(exporter.available(), "no exporter in the fake module")) return false;
    exporter.setOutputPath(first);
    // (no replay is loaded here: past the question, start() says so)
    const QString noReplay = QStringLiteral("Load a replay first.");
    bool okay = Check(!exporter.start() && !exporter.asksToReplace() && exporter.status() == noReplay,
                      "a new file needs no question");
    okay &= Check(exporter.launch(Request(first)) && WaitUntil([&] { return !exporter.running(); }, 20000) &&
                          exporter.finishedPath() == first, "the first export was not saved");
    okay &= Check(!exporter.start() && exporter.asksToReplace() && exporter.status().contains(QStringLiteral("already exists")),
                  "the second export would replace the first one unasked");
    exporter.setOutputPath(folder.filePath(QStringLiteral("other.mp4")));
    okay &= Check(!exporter.asksToReplace() && !exporter.start() && exporter.status() == noReplay,
                  "another file still asked");
    exporter.setOutputPath(first);
    okay &= Check(!exporter.replaceAndStart() && !exporter.asksToReplace(), "replaced without the question");
    okay &= Check(!exporter.start() && exporter.asksToReplace(), "the question did not come back");
    okay &= Check(!exporter.replaceAndStart() && !exporter.asksToReplace() && exporter.status() == noReplay,
                  "Replace did not go on to the export");
    return okay;
}

// Two tabs with a replay each: the file chosen in one is not the other's, and
// neither is the word that it may be replaced.
bool AsksInAnotherTab(const QTemporaryDir &folder, const QString &packs, const QString &replay) {
    using forevertas::viewer::RaceViewerController;
    const QString other = folder.filePath(QStringLiteral("other.Replay.Gbx"));
    if (!Check(QFile::copy(replay, other), "no second replay")) return false;
    RaceViewerController first, second;
    bool okay = true;
    for (const auto &[viewer, path] : {std::pair{&first, replay}, std::pair{&second, other}}) {
        RaceViewerController &tab = *viewer;
        tab.loadMap(packs, path);
        okay &= Check(WaitUntil([&tab] { return tab.loaded() && !tab.loading(); }, 120000), "a tab's map did not load");
    }
    if (!okay) return false;
    const QString output = folder.filePath(QStringLiteral("tab.mp4"));
    const QByteArray earlier("an earlier video");
    {
        QFile file(output);
        okay &= Check(file.open(QIODevice::WriteOnly) && file.write(earlier) == earlier.size(), "no earlier video");
    }
    qputenv("FTRM_FAKE", "");
    qputenv("FTRM_FAKE_FRAME_MS", "100");
    forevertas::viewer::VideoExportController exporter;
    exporter.setViewer(&first);
    exporter.setOutputPath(output);
    okay &= Check(!exporter.start() && exporter.asksToReplace(), "an earlier video needs the question");
    okay &= Check(exporter.replaceAndStart(), "Replace did not start the export");
    exporter.abort();
    okay &= Check(WaitUntil([&] { return !exporter.running(); }, 20000) && exporter.outputPath() == output,
                  "the stopped export lost its file");
    exporter.setViewer(&second);
    okay &= Check(exporter.outputPath().isEmpty() && !exporter.asksToReplace(), "the other tab got this tab's file");
    exporter.setOutputPath(output);
    okay &= Check(!exporter.start() && !exporter.running() && exporter.asksToReplace(),
                  "the other tab would replace the video unasked");
    // Left while it runs: the export keeps its file, and the tab shown then has none.
    okay &= Check(exporter.replaceAndStart(), "Replace did not start the other tab's export");
    exporter.setViewer(&first);
    okay &= Check(exporter.running() && exporter.outputPath() == output, "a running export lost its file");
    exporter.abort();
    okay &= Check(WaitUntil([&] { return !exporter.running(); }, 20000) && exporter.outputPath().isEmpty(),
                  "after the export the first tab got the other's file");
    QFile kept(output);
    okay &= Check(kept.open(QIODevice::ReadOnly) && kept.readAll() == earlier, "the earlier video was replaced");
    for (RaceViewerController *viewer : {&first, &second}) viewer->requestShutdown();
    okay &= Check(WaitUntil([&] { return first.shutdownReady() && second.shutdownReady(); }, 60000), "a tab stays busy");
    return okay;
}

bool ShowsRateAndTimeLeft(const QTemporaryDir &folder) {
    qputenv("FTRM_FAKE", "");
    qputenv("FTRM_FAKE_FRAME_MS", "100");  // its 30 frames in 3 s
    forevertas::viewer::VideoExportController exporter;
    if (!Check(exporter.launch(Request(folder.filePath(QStringLiteral("rate.mp4")))), "no start: rate")) return false;
    const bool shown = WaitUntil([&] {
        return exporter.status().contains(QStringLiteral(" frames/s · ")) &&
               exporter.status().endsWith(QStringLiteral(" s left"));
    }, 15000);
    const QString status = exporter.status();
    exporter.abort();
    WaitUntil([&] { return !exporter.running(); }, 20000);
    return Check(shown, "no frames per second or time left: " + status.toStdString());
}

}  // namespace

int main(int argc, char **argv) {
    if (argc == 3 && std::string(argv[1]) == forevertas::viewer::kVideoExportArgument) {
        QGuiApplication exporter(argc, argv);
        return forevertas::viewer::RunVideoExport(exporter.arguments().at(2));
    }
    if (argc==2 && QString::fromLocal8Bit(argv[1])==QStringLiteral("--preview-failure")) {
        QGuiApplication app(argc,argv);
        forevertas::viewer::ModuleRunPreview card;
        QImage first(2,2,QImage::Format_RGB32); first.fill(Qt::black);
        card.frameDrawn(0,first,{},0);
        const auto error=QStringLiteral("ordinary draw failed");
        card.frameFailed(0,error);
        bool ok=Check(!card.ready() && card.status()==error && card.property("canRetry").toBool(),
                      "failed frame kept old picture or hid its retry state");
        card.frameDrawn(0,first,{},0);
        ok &= Check(!card.ready() && card.status()==error,"late old frame resurrected a failed preview");
        card.setRunning(true); card.setRunning(false);
        ok &= Check(card.property("canRetry").toBool(),"visibility alone caused failed draw retries");
        card.setInputs(QStringLiteral("0.00 press up"));
        ok &= Check(!card.property("canRetry").toBool() && card.status()!=error,
                    "an actual source change did not allow a fresh attempt");
        return ok?0:1;
    }
    qputenv("FOREVERTAS_RENDER_MODULE", FOREVERTAS_FAKE_RENDER_MODULE);
    if (argc == 4 && QString::fromLocal8Bit(argv[1]) == QStringLiteral("--tabs")) {
        QGuiApplication app(argc, argv);
        QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
        QCoreApplication::setApplicationName(QStringLiteral("VideoExportTabs"));
        QStandardPaths::setTestModeEnabled(true);
        QTemporaryDir tabs;
        const bool passed = Check(tabs.isValid(), "no temporary folder") &&
                AsksInAnotherTab(tabs, QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]));
        std::cout << (passed ? "PASS" : "FAIL") << '\n';
        return passed ? 0 : 1;
    }
    QCoreApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("VideoExportProcess"));
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir folder;
    bool okay = Check(folder.isValid(), "no temporary folder");
    if (argc==2 && QString::fromLocal8Bit(argv[1])==QStringLiteral("--preframe-cancel"))
        return okay && StopsDuringSetup(folder) ? 0 : 1;
    if (argc==2 && QString::fromLocal8Bit(argv[1])==QStringLiteral("--last-path"))
        return okay && LastPathOnly(folder) ? 0 : 1;
    // A module can expose readback even if the host could not open Vulkan.
    // These are preconditions, not reasons for the negative test to pass.
    forevertas::viewer::EcoMode::Instance().setOn(false);
    const auto &module = forevertas::viewer::LoadedRenderModule();
    okay &= Check(module.loaded && module.drawPixels && !forevertas::viewer::RenderModuleVulkanReady(),
                  "fake module missing, no readback entry point, or unexpected Vulkan device");
    okay &= Check(!forevertas::viewer::ModuleRunPreview::available(),
                  "preview advertised without a usable window device");


    // MP4 check: whole, cut short, empty
    {
        QFile whole(folder.filePath(QStringLiteral("whole.mp4")));
        whole.open(QIODevice::WriteOnly);
        whole.write(QByteArray("\0\0\0\x10" "ftypisom\0\0\0\0" "\0\0\0\x0c" "mdat" "abcd" "\0\0\0\x08" "moov", 36));
        whole.close();
        QFile cut(folder.filePath(QStringLiteral("cut.mp4")));
        cut.open(QIODevice::WriteOnly);
        cut.write(QByteArray("\0\0\0\x10" "ftypisom\0\0\0\0" "\0\0\0\x40" "mdat" "abcd", 24));
        cut.close();
        okay &= Check(forevertas::viewer::Mp4Complete(whole.fileName()) &&
                              !forevertas::viewer::Mp4Complete(cut.fileName()) &&
                              !forevertas::viewer::Mp4Complete(folder.filePath(QStringLiteral("none.mp4"))),
                      "the MP4 check is wrong");
    }
    okay &= Export(folder, "", true);
    okay &= Export(folder, "crash-after", true);
    okay &= Export(folder, "crash-during", false);
    okay &= Export(folder, "", false, 0.2);
    okay &= NoVulkanDevice(folder);
    okay &= AsksBeforeReplacing(folder);
    okay &= ShowsRateAndTimeLeft(folder);
    std::cout << (okay ? "PASS" : "FAIL") << '\n';
    return okay ? 0 : 1;
}
