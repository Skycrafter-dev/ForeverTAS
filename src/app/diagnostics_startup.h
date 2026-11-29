#ifndef FOREVERTAS_APP_DIAGNOSTICS_STARTUP_H
#define FOREVERTAS_APP_DIAGNOSTICS_STARTUP_H

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QVariantMap>
#include <QObject>
#include <QString>
#include <QVariant>

class QQmlApplicationEngine;
class QQuickWindow;

namespace forevertas::app {

// Opens this session's log in the logs folder (the newest logs kept),
// installs the crash handler (stack, and on Windows a minidump), routes Qt's
// and QML's messages into the log, and records the computer: system, CPU,
// memory, GPUs and drivers. Call right after the QApplication is made.
// prefix names the log files: the app's own, or a helper process's
// (VideoExport-...), whose logs are kept apart.
inline constexpr char kAppLogPrefix[] = "ForeverTAS";
bool StartDiagnostics(const QString &prefix = QLatin1String(kAppLogPrefix));
// Which GPU runtime libraries are loaded, with their versions: call after
// the GPU backends are queried.
void LogLoadedGpuRuntimes();
// Where the window's QML came from: import paths, the ForeverTAS QML plugin
// loaded, the main file, QML settings in the environment and the QML cache.
// Call after the window is loaded.
void LogQmlSetup(const QQmlApplicationEngine &engine);
// The window's graphics: API, renderer and driver, screens, and scene graph
// errors.
void WatchWindow(QQuickWindow *window);
// The last line before a normal exit.
void FinishDiagnostics();

// The logs for QML: Help > Open log folder, and the notice after a session
// that did not close normally.
class DiagnosticsLogs : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString folder READ folder CONSTANT)
    Q_PROPERTY(QString logPath READ logPath CONSTANT)
    Q_PROPERTY(QString previousSessionLog READ previousSessionLog NOTIFY previousSessionChanged)
    Q_PROPERTY(bool previousSessionCrashed READ previousSessionCrashed NOTIFY previousSessionChanged)

public:
    explicit DiagnosticsLogs(QObject *parent = nullptr);

    QString folder() const;
    QString logPath() const;
    // The previous session's log when that session did not close normally.
    QString previousSessionLog() const { return previousSessionLog_; }
    // ... and it left a crash report (not only a forced close).
    bool previousSessionCrashed() const { return previousSessionCrashed_; }

    Q_INVOKABLE bool openFolder() const;
    Q_INVOKABLE void dismissPreviousSession();
    // A line from QML (what the user did).
    Q_INVOKABLE void note(const QString &text) const;

signals:
    void previousSessionChanged();

private:
    QString previousSessionLog_;
    bool previousSessionCrashed_ = false;
};

}  // namespace forevertas::app

#endif
