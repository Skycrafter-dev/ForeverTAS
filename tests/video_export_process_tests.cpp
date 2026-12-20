// The video export in its own process (video_export_process.h), with the
// fake render module (fake_render_module.cpp): a finished export is saved; a
// crash after the file is whole still saves it; a crash before that, or a
// stop, does not, and the app (this process) goes on.
#include "viewer/eco_mode.h"
#include "viewer/module_run_preview.h"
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
        return forevertas::viewer::RunVideoExport(QString::fromLocal8Bit(argv[2]));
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
    okay &= ShowsRateAndTimeLeft(folder);
    std::cout << (okay ? "PASS" : "FAIL") << '\n';
    return okay ? 0 : 1;
}
