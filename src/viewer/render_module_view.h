#ifndef FOREVERTAS_VIEWER_RENDER_MODULE_VIEW_H
#define FOREVERTAS_VIEWER_RENDER_MODULE_VIEW_H

#include "viewer/recorded_frames.h"
#include "viewer/render_module_api.h"
#include "viewer/track_wire.h"

#include <QElapsedTimer>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QQuickItem>
#include <QTimer>
#include <QString>
#include <QImage>
#include <QRect>
#include <QVariantMap>
#include <QVector3D>

#include <memory>
#include <mutex>

#include <vector>

class QThread;

namespace forevertas::viewer {

class RaceViewerController;
class RenderModuleRenderer;

// The race view drawn by an optional render module (render_module_api.h).
// The module draws the loaded map, and the selected run's car, on the
// scene graph's render thread inside ForeverTAS's own OpenGL context, from
// this item's camera at this item's race time, in the same frame as the 3D
// view. The item shows the frame and is a texture provider, so the 3D view
// can paint its map meshes with the same image and keep its own cars and
// overlays in front of or behind them.
class RenderModuleView : public QQuickItem {
    Q_OBJECT
    // Whether a module was found next to the executable and its Vulkan
    // device started (StartRenderModuleVulkan), and this graphics driver can
    // draw its races (race_drawing_check.h).
    Q_PROPERTY(bool available READ available NOTIFY availableChanged)
    // Why a module that was found offers no In-game view ("" when it does).
    Q_PROPERTY(QString problem READ problem NOTIFY availableChanged)
    // The mode's name in the Render list; empty without a module.
    Q_PROPERTY(QString label READ label CONSTANT)
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)
    Q_PROPERTY(QString packsDirectory READ packsDirectory WRITE
                       setPacksDirectory NOTIFY sourceChanged)
    // What the map is built as: FTRM_WORLD_* (RaceViewerController's
    // mapWorld); set along with the map.
    Q_PROPERTY(int mapWorld READ mapWorld WRITE setMapWorld NOTIFY sourceChanged)
    // When the recording's frames were drawn; set along with the map.
    Q_PROPERTY(forevertas::viewer::RecordedFrames recordedFrames READ recordedFrames WRITE setRecordedFrames
                       NOTIFY sourceChanged)
    Q_PROPERTY(QString mapPath READ mapPath WRITE setMapPath NOTIFY
                       sourceChanged)
    // The race view's controller: the module drives its selected run.
    Q_PROPERTY(QObject *viewer READ viewer WRITE setViewer NOTIFY
                       viewerChanged)
    // Race time shown, in milliseconds.
    Q_PROPERTY(double raceTimeMs READ raceTimeMs WRITE setRaceTimeMs NOTIFY
                       frameChanged)
    // Whether the module draws the selected run's car.
    Q_PROPERTY(bool showCar READ showCar WRITE setShowCar NOTIFY
                       frameChanged)
    Q_PROPERTY(bool trackWireframeAvailable READ trackWireframeAvailable CONSTANT)
    Q_PROPERTY(bool showTrackWireframe READ showTrackWireframe WRITE
                       setShowTrackWireframe NOTIFY frameChanged)
    Q_PROPERTY(QVector3D cameraPosition READ cameraPosition WRITE
                       setCameraPosition NOTIFY frameChanged)
    Q_PROPERTY(QVector3D cameraTarget READ cameraTarget WRITE
                       setCameraTarget NOTIFY frameChanged)
    Q_PROPERTY(QVector3D cameraUp READ cameraUp WRITE setCameraUp NOTIFY
                       frameChanged)
    Q_PROPERTY(float fieldOfView READ fieldOfView WRITE setFieldOfView NOTIFY
                       frameChanged)
    Q_PROPERTY(float clipNear READ clipNear WRITE setClipNear NOTIFY
                       frameChanged)
    Q_PROPERTY(float clipFar READ clipFar WRITE setClipFar NOTIFY
                       frameChanged)
    // The map's identity (the viewer's loadedLookKey): another replay of
    // the same map loads nothing. Empty: the map path stands for it.
    Q_PROPERTY(QString mapKey READ mapKey WRITE setMapKey NOTIFY sourceChanged)
    // The maps the other tabs show: kept loaded, so going back to them
    // loads nothing.
    Q_PROPERTY(QStringList keptMapKeys READ keptMapKeys WRITE setKeptMapKeys NOTIFY sourceChanged)
    // True once a frame of the current map is showing.
    Q_PROPERTY(bool ready READ ready NOTIFY readyChanged)
    // What is happening instead, when not ready ("Loading the map…", or
    // why it failed).
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    // While a map loads (status says which step), and for how long so far.
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(int loadingSeconds READ loadingSeconds NOTIFY loadingChanged)
    // The frames' size in pixels, for the 3D view's sampling.
    Q_PROPERTY(QSize frameSize READ frameSize NOTIFY readyChanged)
    // The part of the view the camera frames, in item coordinates, its
    // field of view spanning that part's height (empty: the whole view).
    // The module then draws a larger image centred on it, of which the view
    // shows imageOrigin, frameSize.
    Q_PROPERTY(QRectF framing READ framing WRITE setFraming NOTIFY
                       frameChanged)
    Q_PROPERTY(QSize imageSize READ imageSize NOTIFY frameChanged)
    Q_PROPERTY(QPointF imageOrigin READ imageOrigin NOTIFY frameChanged)

public:
    explicit RenderModuleView(QQuickItem *parent = nullptr);
    ~RenderModuleView() override;

    bool available() const;
    QString problem() const;
    QString label() const;
    bool active() const;
    void setActive(bool active);
    QString packsDirectory() const;
    void setPacksDirectory(const QString &directory);
    QString mapPath() const;
    void setMapPath(const QString &path);
    int mapWorld() const { return mapWorld_; }
    void setMapWorld(int value);
    RecordedFrames recordedFrames() const { return recordedFrames_; }
    void setRecordedFrames(const RecordedFrames &value);
    QString mapKey() const { return mapKey_; }
    void setMapKey(const QString &key);
    QStringList keptMapKeys() const { return keptMapKeys_; }
    void setKeptMapKeys(const QStringList &keys);
    QObject *viewer() const;
    void setViewer(QObject *viewer);
    double raceTimeMs() const;
    void setRaceTimeMs(double timeMs);
    bool showCar() const;
    void setShowCar(bool show);
    bool trackWireframeAvailable() const;
    bool showTrackWireframe() const;
    void setShowTrackWireframe(bool show);
    QVector3D cameraPosition() const;
    void setCameraPosition(const QVector3D &position);
    QVector3D cameraTarget() const;
    void setCameraTarget(const QVector3D &target);
    QVector3D cameraUp() const;
    void setCameraUp(const QVector3D &up);
    float fieldOfView() const;
    void setFieldOfView(float degrees);
    float clipNear() const;
    void setClipNear(float distance);
    float clipFar() const;
    void setClipFar(float distance);
    bool ready() const;
    QString status() const;
    bool loading() const;
    int loadingSeconds() const;
    QSize frameSize() const;
    QRectF framing() const;
    void setFraming(const QRectF &framing);
    QSize imageSize() const;
    QPointF imageOrigin() const;

    bool isTextureProvider() const override;
    QSGTextureProvider *textureProvider() const override;

signals:
    void availableChanged();
    void activeChanged();
    void sourceChanged();
    void viewerChanged();
    void frameChanged();
    void readyChanged();
    void statusChanged();
    void loadingChanged();

protected:
    QSGNode *updatePaintNode(QSGNode *node, UpdatePaintNodeData *) override;
    void geometryChange(const QRectF &newGeometry,
                        const QRectF &oldGeometry) override;
    void releaseResources() override;

private:
    void startLoad();
    void loadPrepared(FtrmModule *module, const QString &error,
                      quint64 source);
    void uploadFinished(quint64 source, const QString &identity, const QString &error, const QString &notice);
    // Once the bindings settle: a new map loads unless still loaded.
    void sourceMayHaveChanged();
    void checkSource();
    QString wantedIdentity() const;
    QStringList keptIdentities() const;
    void frameDrawn(quint64 source);
    void frameFailed(quint64 source, const QString &error);
    void imageFailed(quint64 source, const QString &error);
    void refreshControls();
    void refreshTrackWire();
    void cleanup();
    void reloadLater();
    // Eco mode: no map stays loaded but the one shown, none once another
    // view is chosen.
    void ecoModeChanged();
    void letGoOfMaps();
    void letGoOfPrepared();
    // The graphics card was lost and the module's device replaced
    // (render_module_library.h): the maps are loaded again on the new one.
    void deviceReplaced();
    void setFrameValue(bool changed);
    void setStatus(const QString &status);
    void setReady(bool ready);
    void setLoading(bool loading);
    QSize pixelSize() const;
    // The module's image and where the view's top left falls in it, and the
    // field of view that image needs.
    void imageLayout(QSize *size, QPointF *origin, float *fieldOfView) const;
    void ensureRenderer() const;

    bool active_ = false;
    QString packsDirectory_;
    QString mapPath_;
    int mapWorld_ = 0;   // FTRM_WORLD_GAME
    RecordedFrames recordedFrames_;
    QString mapKey_;
    QStringList keptMapKeys_;
    // The map shown (packs + map key), and those the renderer holds.
    QString identity_;
    QSet<QString> loaded_;
    // Bumped when loaded_ is forgotten; the renderer has it since its last sync.
    quint64 round_ = 1;
    bool sourceCheckQueued_ = false;
    QString loadingIdentity_;
    QString preparedIdentity_;
    QPointer<RaceViewerController> viewer_;
    // The viewer's wire (refreshTrackWire), the map it is for (as identity_)
    // and its revision.
    std::shared_ptr<const TrackWire> trackWire_;
    QString trackWireIdentity_;
    quint64 trackWireRevision_ = 0;
    double raceTimeMs_ = 0.0;
    bool showCar_ = true;
    bool showTrackWireframe_ = false;
    QVector3D cameraPosition_{};
    QVector3D cameraTarget_{0.0f, 0.0f, 1.0f};
    QVector3D cameraUp_{0.0f, 1.0f, 0.0f};
    float fieldOfView_ = 60.0f;
    float clipNear_ = 0.2f;
    float clipFar_ = 50000.0f;
    bool ready_ = false;
    QString status_;
    // The module's note on how it draws the map (shown once it draws).
    QString notice_;
    bool loading_ = false;
    QElapsedTimer loadingClock_;
    QTimer loadingTick_;
    QTimer imageRetry_;
    // When the map was last loaded again after a failed frame.
    QElapsedTimer reloadedAfterFailure_;
    QSize frameSize_;
    QRectF framing_;

    // Which packs + map is wanted; bumped on every change.
    quint64 source_ = 0;
    // The source loading or loaded (0: none).
    quint64 loadingSource_ = 0;
    QThread *loader_ = nullptr;
    // RenderModuleDeviceGeneration when the loader started
    int loadGeneration_ = 0;
    // Prepared on the loader, handed to the render thread in sync.
    FtrmModule *prepared_ = nullptr;
    quint64 preparedSource_ = 0;

    std::vector<FtrmControl> controls_;
    quint64 controlsRevision_ = 1;

    // Lives on the render thread.
    mutable RenderModuleRenderer *renderer_ = nullptr;
};

}  // namespace forevertas::viewer

#endif
