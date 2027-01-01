#ifndef FOREVERTAS_VIEWER_VIDEO_EXPORT_CONTROLLER_H
#define FOREVERTAS_VIEWER_VIDEO_EXPORT_CONTROLLER_H

#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QTemporaryDir>
#include <QTimer>

#include <memory>

namespace forevertas::viewer {

class RaceViewerController;

// Renders the race view's selected run to an MP4 file as the game shows a
// replay, with a render module that can (render_module_api.h), in a process
// of its own (video_export_process.h).
class VideoExportController : public QObject {
    Q_OBJECT
    // Whether this build can export video.
    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(QObject *viewer READ viewer WRITE setViewer NOTIFY
                       viewerChanged)
    Q_PROPERTY(QString outputPath READ outputPath WRITE setOutputPath NOTIFY
                       settingsChanged)
    // The game's race camera: 1, 2 or 3.
    Q_PROPERTY(int camera READ camera WRITE setCamera NOTIFY settingsChanged)
    Q_PROPERTY(int videoWidth READ videoWidth WRITE setVideoWidth NOTIFY
                       settingsChanged)
    Q_PROPERTY(int videoHeight READ videoHeight WRITE setVideoHeight NOTIFY
                       settingsChanged)
    Q_PROPERTY(int framesPerSecond READ framesPerSecond WRITE
                       setFramesPerSecond NOTIFY settingsChanged)
    // "av1" (smallest files for the quality) or "h264" (plays on every device)
    Q_PROPERTY(QString format READ format WRITE setFormat NOTIFY settingsChanged)
    Q_PROPERTY(bool running READ running NOTIFY stateChanged)
    Q_PROPERTY(bool stopping READ stopping NOTIFY stateChanged)
    // start() did nothing: the file exists. replaceAndStart() replaces it;
    // another file, or start() once it is gone, ends the question.
    Q_PROPERTY(bool asksToReplace READ asksToReplace NOTIFY stateChanged)
    Q_PROPERTY(bool canForceStop READ canForceStop NOTIFY stateChanged)
    // 0 to 1 while running.
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QString status READ status NOTIFY stateChanged)
    // The last file finished.
    Q_PROPERTY(QString finishedPath READ finishedPath NOTIFY stateChanged)

public:
    explicit VideoExportController(QObject *parent = nullptr);
    ~VideoExportController() override;

    bool available() const;
    QObject *viewer() const;
    void setViewer(QObject *viewer);
    QString outputPath() const;
    void setOutputPath(const QString &path);
    int camera() const;
    void setCamera(int camera);
    int videoWidth() const;
    void setVideoWidth(int width);
    int videoHeight() const;
    void setVideoHeight(int height);
    int framesPerSecond() const;
    void setFramesPerSecond(int framesPerSecond);
    QString format() const { return format_; }
    void setFormat(const QString &format);
    bool running() const;
    bool stopping() const { return stopping_; }
    bool canForceStop() const { return canForceStop_; }
    bool asksToReplace() const { return asksToReplace_; }
    double progress() const;
    QString status() const;
    QString finishedPath() const;

    // Asks where to save, with the system's dialog.
    Q_INVOKABLE bool chooseOutput();
    Q_INVOKABLE bool start();
    Q_INVOKABLE bool replaceAndStart();
    Q_INVOKABLE void abort();
    Q_INVOKABLE void forceStop();
    Q_INVOKABLE void showFinished() const;
    // Starts the exporter on a request as start() writes it (tests call it
    // with a request of their own).
    bool launch(const QJsonObject &request);

    // For the app's close (viewer_shutdown.h). GUI thread.
    static bool AnyRunning();
    // Stops every export; one that does not stop by itself is killed.
    static void StopAllForClose();
    // Ends them at once, their unfinished files removed.
    static void KillAll();

signals:
    void viewerChanged();
    void settingsChanged();
    void stateChanged();
    void progressChanged();

private:
    void stopForClose();
    void killNow();
    void finish(bool succeeded, const QString &error);
    void pollProgress();
    QJsonObject exporterStatus() const;
    void exporterFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void saveSettings() const;
    QString defaultOutputPath() const;
    QString replayPath() const;
    void replayMayHaveChanged();

    QPointer<RaceViewerController> viewer_;
    QString outputPath_;
    QString outputFolder_;
    QString outputReplay_;   // the replay it was chosen for
    // The file the user said may be replaced, until an export is saved there.
    QString mayReplace_;
    bool asksToReplace_ = false;
    int camera_ = 1;
    int videoWidth_ = 1920;
    int videoHeight_ = 1080;
    int framesPerSecond_ = 60;
    QString format_ = QStringLiteral("av1");
    bool running_ = false;
    double progress_ = 0.0;
    QString status_;
    QString finishedPath_;
    QString runningPath_;

    QProcess *process_ = nullptr;
    // The files shared with the exporter.
    std::unique_ptr<QTemporaryDir> exchange_;
    QString exporterLog_;
    QTimer progressTimer_, stopGrace_;
    std::unique_ptr<QTemporaryDir> outputStage_;
    QString stagedPath_;
    int framesDone_ = 0;
    int frameCount_ = 0;
    // The frames per second, from the first frame drawn (the map's loading
    // before it doesn't count).
    QElapsedTimer drawingClock_;
    int firstFrameDrawn_ = -1;
    bool stopping_ = false, canForceStop_ = false, closing_ = false;
};

}  // namespace forevertas::viewer

#endif
