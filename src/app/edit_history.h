#ifndef FOREVERTAS_APP_EDIT_HISTORY_H
#define FOREVERTAS_APP_EDIT_HISTORY_H

#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <vector>

namespace forevertas::viewer {
class RaceViewerController;
}

namespace forevertas::app {

class SearchController;

// Undo and redo for a tab's edits (QML: EditHistory): its search settings,
// targets, the app's preferences that shape a search, the whiteboard, the
// race view's looks and render mode. Changes close together make one step
// (180 ms after the last; a drag, between beginGesture and endGesture, one
// step); at most 500 steps back. The snapshots share their text with the
// settings (a long run's base script is not copied).
class EditHistory : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject *controller READ controller WRITE setController NOTIFY sourcesChanged)
    Q_PROPERTY(QObject *viewer READ viewer WRITE setViewer NOTIFY sourcesChanged)
    Q_PROPERTY(QString renderMode READ renderMode WRITE setRenderMode NOTIFY renderModeChanged)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY stateChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY stateChanged)
    // Restoring a step (its changes are not new steps)
    Q_PROPERTY(bool restoring READ restoring NOTIFY stateChanged)
    Q_PROPERTY(int gestureDepth READ gestureDepth NOTIFY stateChanged)

public:
    explicit EditHistory(QObject *parent = nullptr);

    QObject *controller() const;
    void setController(QObject *controller);
    QObject *viewer() const;
    void setViewer(QObject *viewer);
    QString renderMode() const { return renderMode_; }
    void setRenderMode(const QString &mode);
    bool canUndo() const { return position_ > 0 || pending_; }
    bool canRedo() const { return position_ + 1 < static_cast<int>(states_.size()); }
    bool restoring() const { return restoring_; }
    int gestureDepth() const { return gestureDepth_; }

    // Something changed: a step soon.
    Q_INVOKABLE void noteChange();
    // Starts over from how things are now.
    Q_INVOKABLE void reset();
    Q_INVOKABLE void beginGesture();
    Q_INVOKABLE void endGesture();
    // Whether there was a step to go to.
    Q_INVOKABLE bool undo();
    Q_INVOKABLE bool redo();

signals:
    void sourcesChanged();
    void renderModeChanged();
    void stateChanged();
    // A step restored a render mode (the window's to set).
    void renderModeRequested(const QString &mode);

private:
    struct Snapshot {
        QVariantMap scalars;
        QString algorithmId;
        QVariantMap algorithmSettings;
        QString evaluationId;
        QVariantMap evaluationSettings;
        QVariantList passes;
        QVariantList cuboids;
        QVariantList volumes;
        QVariantList poses;
        quint64 whiteboard = 0;
        QString telemetryScript;
        QVariantMap styles;
        QString renderMode;
        bool operator==(const Snapshot &other) const;
    };

    void connectSources();
    Snapshot capture() const;
    QVariantList passes() const;
    void settle();
    void restore(const Snapshot &snapshot);
    void pruneWhiteboard();

    QPointer<SearchController> controller_;
    QPointer<viewer::RaceViewerController> viewer_;
    QString renderMode_ = QStringLiteral("textured");
    std::vector<Snapshot> states_;
    int position_ = 0;
    bool restoring_ = false;
    bool pending_ = false;
    qint64 lastSignal_ = 0;
    int gestureDepth_ = 0;
    QTimer settleTimer_;
    QList<QMetaObject::Connection> connections_;
};

}  // namespace forevertas::app

#endif
