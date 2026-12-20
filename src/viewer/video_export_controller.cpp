#include "viewer/video_export_controller.h"

#include <filesystem>
#include "app/app_settings.h"
#include "diagnostics/diagnostics_log.h"

#include "app/system_file_dialog.h"
#include "viewer/race_drawing_check.h"
#include "viewer/race_viewer_controller.h"
#include "viewer/render_module_library.h"
#include "viewer/video_export_process.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace forevertas::viewer {
namespace {

// "1 h 05 min", "4 min 05 s", "35 s"
QString TimeLeft(double seconds) {
    const qint64 whole = std::max<qint64>(0, std::llround(seconds));
    const auto twoDigits = [](qint64 value) { return QStringLiteral("%1").arg(value, 2, 10, QLatin1Char('0')); };
    if (whole >= 3600)
        return VideoExportController::tr("%1 h %2 min").arg(whole / 3600).arg(twoDigits(whole / 60 % 60));
    if (whole >= 60) return VideoExportController::tr("%1 min %2 s").arg(whole / 60).arg(twoDigits(whole % 60));
    return VideoExportController::tr("%1 s").arg(whole);
}

constexpr char kSettingsGroup[] = "videoExport/";

}  // namespace

VideoExportController::VideoExportController(QObject *parent)
    : QObject(parent) {
    app::AppSettings &settings = app::AppSettings::Instance();
    const QString group = QString::fromLatin1(kSettingsGroup);
    camera_ = std::clamp(settings.value(group + QStringLiteral("camera"), 1).toInt(), 1, 3);
    videoWidth_ = settings.value(group + QStringLiteral("width"), 1920).toInt();
    videoHeight_ = settings.value(group + QStringLiteral("height"), 1080).toInt();
    framesPerSecond_ = settings.value(group + QStringLiteral("fps"), 60).toInt();
    format_ = settings.value(group + QStringLiteral("format"), QStringLiteral("av1")).toString() == QLatin1String("h264")
            ? QStringLiteral("h264") : QStringLiteral("av1");
    progressTimer_.setInterval(100);
    connect(&progressTimer_, &QTimer::timeout, this,
            &VideoExportController::pollProgress);
    stopGrace_.setSingleShot(true);
    stopGrace_.setInterval(1200);
    connect(&stopGrace_, &QTimer::timeout, this, [this] {
        if (!stopping_ || !process_ || process_->state()==QProcess::NotRunning) return;
        // Independent of the renderer's frame callbacks. Only our own export child.
        canForceStop_ = true;
        status_ = tr("The exporter has not stopped. You can force stop it.");
        emit stateChanged();
        if (process_) process_->terminate();
    });
}

VideoExportController::~VideoExportController() {
    if (process_ != nullptr) {
        // stopped, and given a moment to remove its unfinished file
        disconnect(process_, nullptr, this, nullptr);
        QFile stop(QDir(exchange_->path()).filePath(QStringLiteral("stop")));
        static_cast<void>(stop.open(QIODevice::WriteOnly));
        if (!process_->waitForFinished(3000)) process_->kill();
        process_->waitForFinished(1000);
    }
}

bool VideoExportController::available() const {
    return LoadedRenderModule().exportVideo != nullptr && KnownRaceDrawing() != RaceDrawing::Fails;
}

QObject *VideoExportController::viewer() const { return viewer_; }

void VideoExportController::setViewer(QObject *viewer) {
    auto *const controller = qobject_cast<RaceViewerController *>(viewer);
    if (viewer_ == controller) {
        return;
    }
    viewer_ = controller;
    emit viewerChanged();
}

QString VideoExportController::outputPath() const { return outputPath_; }

void VideoExportController::setOutputPath(const QString &path) {
    if (outputPath_ == path) {
        return;
    }
    outputPath_ = path;
    emit settingsChanged();
}

int VideoExportController::camera() const { return camera_; }

void VideoExportController::setCamera(int camera) {
    camera = std::clamp(camera, 1, 3);
    if (camera_ == camera) {
        return;
    }
    camera_ = camera;
    saveSettings();
    emit settingsChanged();
}

int VideoExportController::videoWidth() const { return videoWidth_; }

void VideoExportController::setVideoWidth(int width) {
    width = std::clamp(width & ~1, 320, 7680);
    if (videoWidth_ == width) {
        return;
    }
    videoWidth_ = width;
    saveSettings();
    emit settingsChanged();
}

int VideoExportController::videoHeight() const { return videoHeight_; }

void VideoExportController::setVideoHeight(int height) {
    height = std::clamp(height & ~1, 240, 4320);
    if (videoHeight_ == height) {
        return;
    }
    videoHeight_ = height;
    saveSettings();
    emit settingsChanged();
}

int VideoExportController::framesPerSecond() const { return framesPerSecond_; }

void VideoExportController::setFramesPerSecond(int framesPerSecond) {
    framesPerSecond = std::clamp(framesPerSecond, 10, 240);
    if (framesPerSecond_ == framesPerSecond) {
        return;
    }
    framesPerSecond_ = framesPerSecond;
    saveSettings();
    emit settingsChanged();
}

void VideoExportController::setFormat(const QString &format) {
    const QString value = format == QLatin1String("h264") ? QStringLiteral("h264") : QStringLiteral("av1");
    if (format_ == value) return;
    format_ = value;
    saveSettings();
    emit settingsChanged();
}

bool VideoExportController::running() const { return running_; }

double VideoExportController::progress() const { return progress_; }

QString VideoExportController::status() const { return status_; }

QString VideoExportController::finishedPath() const { return finishedPath_; }

bool VideoExportController::chooseOutput() {
    const QString initial =
            outputPath_.isEmpty() ? defaultOutputPath() : outputPath_;
    QString selected = app::OpenSystemSaveDialog(
            QStringLiteral("Export to MP4"), initial,
            QStringLiteral("MP4 video"), QStringLiteral("mp4"));
    if (selected.isEmpty()) {
        return false;
    }
    if (QFileInfo(selected).suffix().isEmpty()) {
        selected += QStringLiteral(".mp4");
    }
    setOutputPath(selected);
    return true;
}

bool VideoExportController::start() {
    if (running_) return false;
    if (!finishedPath_.isEmpty()) { finishedPath_.clear(); emit stateChanged(); }
    if (!available()) {
        return false;
    }
    if (viewer_ == nullptr || !viewer_->loaded()) {
        status_ = tr("Load a replay first.");
        emit stateChanged();
        return false;
    }
    if (outputPath_.isEmpty()) {
        setOutputPath(defaultOutputPath());
    }
    QDir().mkpath(QFileInfo(outputPath_).absolutePath());

    QJsonArray controls;
    for (const FtrmControl &control : RenderModuleControls(viewer_->selectedRunInputs())) {
        controls.append(QJsonArray{control.timeMs, control.control, control.value});
    }
    const QJsonObject request{
            {QStringLiteral("packs"), viewer_->loadedPacksDirectory()},
            {QStringLiteral("cache"), RenderModuleCacheDirectory()},
            {QStringLiteral("map"), viewer_->loadedReplayPath()},
            {QStringLiteral("output"), outputPath_},
            {QStringLiteral("durationMs"), static_cast<int>(viewer_->durationMs())},
            {QStringLiteral("camera"), camera_},
            {QStringLiteral("width"), videoWidth_},
            {QStringLiteral("height"), videoHeight_},
            {QStringLiteral("framesPerSecond"), framesPerSecond_},
            {QStringLiteral("format"), format_},
            {QStringLiteral("float64"), KnownRaceDrawing() != RaceDrawing::WorksWithoutFloat64},
            {QStringLiteral("controls"), controls}};
    return launch(request);
}

bool VideoExportController::launch(const QJsonObject &request) {
    if (running_) {
        return false;
    }
    if (!finishedPath_.isEmpty()) { finishedPath_.clear(); emit stateChanged(); }
    exchange_ = std::make_unique<QTemporaryDir>();
    if (!exchange_->isValid()) {
        exchange_.reset();
        status_ = tr("The video could not be made: no folder for the exporter.");
        emit stateChanged();
        return false;
    }
    const auto destination = request.value(QStringLiteral("output")).toString();
    const auto parent = QFileInfo(destination).absoluteDir();
    outputStage_ = std::make_unique<QTemporaryDir>(parent.filePath(QStringLiteral(".forevertas-export-XXXXXX")));
    if (destination.isEmpty() || !outputStage_->isValid()) {
        outputStage_.reset(); exchange_.reset();
        status_ = tr("The video could not be made: no writable staging folder beside the destination.");
        emit stateChanged(); return false;
    }
    stagedPath_ = QDir(outputStage_->path()).filePath(QStringLiteral("movie.mp4"));
    auto stagedRequest = request;
    stagedRequest.insert(QStringLiteral("output"), stagedPath_);
    QSaveFile requestFile(QDir(exchange_->path()).filePath(QStringLiteral("request.json")));
    if (!requestFile.open(QIODevice::WriteOnly) ||
        requestFile.write(QJsonDocument(stagedRequest).toJson(QJsonDocument::Compact)) < 0 || !requestFile.commit()) {
        outputStage_.reset(); exchange_.reset();
        status_ = tr("The video could not be made: the export request could not be written.");
        emit stateChanged();
        return false;
    }

    framesDone_ = 0;
    frameCount_ = 0;
    firstFrameDrawn_ = -1;
    progress_ = 0.0;
    stopping_ = false;
    exporterLog_.clear();
    running_ = true;
    runningPath_ = request.value(QStringLiteral("output")).toString();
    status_ = tr("Loading the map…");
    diagnostics::Log("video export: %s, %s %dx%d at %d fps, camera %d, %d ms, %lld controls, map %s",
                     qUtf8Printable(runningPath_), qUtf8Printable(request.value(QStringLiteral("format")).toString()),
                     request.value(QStringLiteral("width")).toInt(),
                     request.value(QStringLiteral("height")).toInt(),
                     request.value(QStringLiteral("framesPerSecond")).toInt(),
                     request.value(QStringLiteral("camera")).toInt(),
                     request.value(QStringLiteral("durationMs")).toInt(),
                     static_cast<long long>(request.value(QStringLiteral("controls")).toArray().size()),
                     qUtf8Printable(request.value(QStringLiteral("map")).toString()));
    emit progressChanged();
    emit stateChanged();

    process_ = new QProcess(this);
    process_->setProcessChannelMode(QProcess::ForwardedChannels);
    connect(process_, &QProcess::finished, this,
            [this](int exitCode, QProcess::ExitStatus exitStatus) { exporterFinished(exitCode, exitStatus); });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) exporterFinished(-1, QProcess::CrashExit);
    });
    // this program again (video_export_process.h)
    const QString program = QCoreApplication::applicationFilePath();
    diagnostics::Log("video export: starting the exporter %s", qUtf8Printable(program));
    process_->start(program, {QString::fromLatin1(kVideoExportArgument), exchange_->path()});
    progressTimer_.start();
    return true;
}

void VideoExportController::abort() {
    if (running_ && !stopping_) {
        stopping_ = true;
        QFile stop(QDir(exchange_->path()).filePath(QStringLiteral("stop")));
        static_cast<void>(stop.open(QIODevice::WriteOnly));
        stopGrace_.start();
        status_ = tr("Stopping…");
        emit stateChanged();
    }
}

void VideoExportController::forceStop() {
    if (stopping_ && canForceStop_ && process_) process_->kill();
}

void VideoExportController::showFinished() const {
    if (!finishedPath_.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(
                QFileInfo(finishedPath_).absolutePath()));
    }
}

QJsonObject VideoExportController::exporterStatus() const {
    if (exchange_ == nullptr) return {};
    QFile file(QDir(exchange_->path()).filePath(QStringLiteral("status.json")));
    if (!file.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    return document.isObject() ? document.object() : QJsonObject{};
}

void VideoExportController::pollProgress() {
    const QJsonObject exporter = exporterStatus();
    if (exporter.isEmpty()) return;
    const QString log = exporter.value(QStringLiteral("log")).toString();
    if (!log.isEmpty() && log != exporterLog_) {
        exporterLog_ = log;
        diagnostics::Log("video export: the exporter's log is %s", qUtf8Printable(log));
    }
    const int count = exporter.value(QStringLiteral("count")).toInt();
    const int done = exporter.value(QStringLiteral("done")).toInt();
    if (count <= 0) {
        return;
    }
    if (done > 0 && firstFrameDrawn_ < 0) {
        firstFrameDrawn_ = done;
        drawingClock_.start();
    }
    const double seconds = firstFrameDrawn_ >= 0 ? drawingClock_.elapsed() / 1000.0 : 0.0;
    const double framesPerSecond = seconds >= 1.0 ? (done - firstFrameDrawn_) / seconds : 0.0;
    if (done * 10 / count != framesDone_ * 10 / std::max(1, frameCount_) || frameCount_ == 0) {
        diagnostics::Log("video export: frame %d of %d (%.1f frames/s)", done, count, framesPerSecond);
    }
    framesDone_ = done;
    frameCount_ = count;
    const double progress = static_cast<double>(done) / count;
    if (progress != progress_) {
        progress_ = progress;
        emit progressChanged();
    }
    if (!stopping_) {
        QString status = tr("Frame %1 of %2").arg(done).arg(count);
        if (framesPerSecond > 0.0) {
            status += tr(" · %1 frames/s · %2 left")
                              .arg(framesPerSecond, 0, 'f', framesPerSecond < 10.0 ? 1 : 0)
                              .arg(TimeLeft((count - done) / framesPerSecond));
        }
        if (status != status_) {
            status_ = status;
            emit stateChanged();
        }
    }
}

void VideoExportController::exporterFinished(int exitCode, QProcess::ExitStatus exitStatus) {
    if (process_ == nullptr) return;
    pollProgress();
    const QJsonObject exporter = exporterStatus();
    const bool returned = exporter.contains(QStringLiteral("returned"));
    const bool succeeded = exporter.value(QStringLiteral("returned")).toInt() != 0;
    const QString error = exporter.value(QStringLiteral("error")).toString();
    const QString exit = exitStatus == QProcess::NormalExit
            ? QStringLiteral("exit code %1").arg(exitCode)
            : QStringLiteral("crashed, code 0x%1").arg(static_cast<quint32>(exitCode), 8, 16, QLatin1Char('0'));
    diagnostics::Log("video export: the exporter closed (%s), the module %s", qUtf8Printable(exit),
                     returned ? (succeeded ? "succeeded" : "failed") : "never returned");
    process_->deleteLater();
    process_ = nullptr;
    exchange_.reset();
    if (returned) {
        finish(succeeded && !stopping_, error);
        return;
    }
    // It stopped inside the module: after the last frame, the file may be whole.
    const bool allFrames = frameCount_ > 0 && framesDone_ == frameCount_;
    if (allFrames && !stopping_ && Mp4Complete(stagedPath_)) {
        diagnostics::Log("video export: %s is a complete MP4", qUtf8Printable(runningPath_));
        finish(true, {});
        return;
    }
    if (stopping_) {
        finish(false, {});
        return;
    }
    finish(false, exporterLog_.isEmpty()
                          ? tr("The exporter stopped unexpectedly (%1).").arg(exit)
                          : tr("The exporter stopped unexpectedly (%1). Its log: %2")
                                    .arg(exit, QDir::toNativeSeparators(exporterLog_)));
}

void VideoExportController::finish(bool succeeded, const QString &error) {
    progressTimer_.stop(); stopGrace_.stop();
    canForceStop_ = false; running_ = false;
    QString failure = error;
    if (succeeded) {
        if (!Mp4Complete(stagedPath_)) {
            succeeded = false;
            failure = tr("The exporter did not produce a complete MP4.");
        } else {
            // Same filesystem, atomic replacement. Until this point even a stopped
            // or crashed encoder cannot truncate the user's previous video.
            std::error_code ec;
            std::filesystem::rename(QFileInfo(stagedPath_).filesystemAbsoluteFilePath(),
                                    QFileInfo(runningPath_).filesystemAbsoluteFilePath(), ec);
            if (ec) {
                succeeded = false;
                outputStage_->setAutoRemove(false); // a finished video, not disposable partial output
                failure = tr("Could not replace %1. The finished video is at %2.")
                              .arg(QDir::toNativeSeparators(runningPath_),QDir::toNativeSeparators(stagedPath_));
            }
        }
    }
    outputStage_.reset(); stagedPath_.clear();
    if (succeeded) {
        progress_ = 1.0;
        finishedPath_ = runningPath_;
        status_ = tr("Saved %1").arg(QDir::toNativeSeparators(runningPath_));
    } else if (stopping_) {
        status_ = tr("Stopped.");
    } else {
        status_ = failure.isEmpty() ? tr("The video could not be made.") : failure;
    }
    stopping_ = false;
    diagnostics::Log("video export: %s", qUtf8Printable(status_));
    emit progressChanged();
    emit stateChanged();
}

void VideoExportController::saveSettings() const {
    app::AppSettings &settings = app::AppSettings::Instance();
    const QString group = QString::fromLatin1(kSettingsGroup);
    settings.setValue(group + QStringLiteral("camera"), camera_);
    settings.setValue(group + QStringLiteral("width"), videoWidth_);
    settings.setValue(group + QStringLiteral("height"), videoHeight_);
    settings.setValue(group + QStringLiteral("fps"), framesPerSecond_);
    settings.setValue(group + QStringLiteral("format"), format_);
}

QString VideoExportController::defaultOutputPath() const {
    QString folder =
            QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    if (folder.isEmpty()) {
        folder = QDir::homePath();
    }
    QString name = QStringLiteral("run");
    if (viewer_ != nullptr && !viewer_->loadedReplayPath().isEmpty()) {
        name = QFileInfo(viewer_->loadedReplayPath()).fileName();
        for (const QString &suffix :
             {QStringLiteral(".Replay.Gbx"), QStringLiteral(".Challenge.Gbx"),
              QStringLiteral(".Gbx")}) {
            if (name.endsWith(suffix, Qt::CaseInsensitive)) {
                name.chop(suffix.size());
                break;
            }
        }
    }
    return folder + QLatin1Char('/') + name + QStringLiteral(".mp4");
}

}  // namespace forevertas::viewer
