// The video export in its own process (video_export_process.h), with the
// fake render module (fake_render_module.cpp): a finished export is saved; a
// crash after the file is whole still saves it; a crash before that, or a
// stop, does not, and the app (this process) goes on.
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
    const QString output = folder.filePath(QStringLiteral("run-%1.mp4").arg(QString::fromLatin1(ending)));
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
    qputenv("FOREVERTAS_RENDER_MODULE", FOREVERTAS_FAKE_RENDER_MODULE);
    QCoreApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("ForeverTASTests"));
    QCoreApplication::setApplicationName(QStringLiteral("VideoExportProcess"));
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir folder;
    bool okay = Check(folder.isValid(), "no temporary folder");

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
