#ifndef FOREVERTAS_VIEWER_MODULE_RUN_PREVIEW_H
#define FOREVERTAS_VIEWER_MODULE_RUN_PREVIEW_H

#include "viewer/render_module_api.h"

#include <QElapsedTimer>
#include <QImage>
#include <QPointer>
#include <QQuickItem>
#include <QTimer>
#include <QVector3D>

#include <cstdint>
#include <vector>

namespace forevertas::viewer {

class RaceViewerController;

// A small live picture of a run as the game draws it (the render module's
// In-game view), for the tabs', TASes' and History's cards: the run plays
// in a loop, followed by TMUF's race camera. One module loads the
// map for every preview (kept for the next one on the same map) and draws
// on a thread of its own, copying each frame through memory.
class ModuleRunPreview : public QQuickItem {
    Q_OBJECT
    // Whether this app has a module that can draw these pictures, and eco
    // mode is off (eco_mode.h).
    Q_PROPERTY(bool available READ available NOTIFY availableChanged)
    // The viewer whose map the run is on (its Packs directory and map).
    Q_PROPERTY(QObject *viewer READ viewer WRITE setViewer NOTIFY sourceChanged)
    // The run's inputs, as an input script.
    Q_PROPERTY(QString inputs READ inputs WRITE setInputs NOTIFY sourceChanged)
    // Plays while true (a card shown).
    Q_PROPERTY(bool running READ running WRITE setRunning NOTIFY runningChanged)
    // The race time each loop starts at (ms).
    Q_PROPERTY(double startMs READ startMs WRITE setStartMs NOTIFY sourceChanged)
    // A first picture is shown.
    Q_PROPERTY(bool ready READ ready NOTIFY readyChanged)
    Q_PROPERTY(bool canRetry READ canRetry NOTIFY failureChanged)
    // What it is doing or why it shows nothing, for the card.
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)

public:
    explicit ModuleRunPreview(QQuickItem *parent = nullptr);
    ~ModuleRunPreview() override;

    static bool available();
    // Lets go of the map the previews keep loaded (eco mode turned on).
    static void ReleaseMap();
    QObject *viewer() const;
    void setViewer(QObject *viewer);
    QString inputs() const { return inputs_; }
    void setInputs(const QString &inputs);
    bool running() const { return running_; }
    void setRunning(bool running);
    double startMs() const { return startMs_; }
    void setStartMs(double startMs);
    bool ready() const { return ready_; }
    QString status() const { return status_; }
    bool canRetry() const { return failed_; }
    Q_INVOKABLE void retry();

    // From the drawing thread (queued): a frame, or why there is none.
    void frameDrawn(quint64 request, const QImage &image, const QVector3D &car, double raceTimeMs);
    void frameFailed(quint64 request, const QString &error);
    void loading(quint64 request);

signals:
    void availableChanged();
    void sourceChanged();
    void runningChanged();
    void readyChanged();
    void failureChanged();
    void statusChanged();

protected:
    QSGNode *updatePaintNode(QSGNode *node, UpdatePaintNodeData *data) override;

private:
    void resetSource();
    void tick();
    void requestFrame();
    void setReady(bool ready);
    void setStatus(const QString &status);

    QPointer<RaceViewerController> viewer_;
    QString sourceMap_, sourcePath_;
    bool sourceLoaded_ = false, sourceLoading_ = false;
    bool failed_ = false;
    QString inputs_;
    bool running_ = false;
    bool ready_ = false;
    QString status_;
    QTimer timer_;
    QElapsedTimer clock_;
    // The run's controls and how long one loop lasts.
    std::vector<FtrmControl> controls_;
    quint64 controlsRevision_ = 0;
    double loopMs_ = 0.0;
    double startMs_ = 0.0;
    double raceTimeMs_ = 0.0;
    quint64 request_ = 0;
    bool inFlight_ = false;
    QImage image_;
    bool imageChanged_ = false;
};

}  // namespace forevertas::viewer

#endif
