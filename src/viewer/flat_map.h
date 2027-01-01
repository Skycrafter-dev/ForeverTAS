#ifndef FOREVERTAS_VIEWER_FLAT_MAP_H
#define FOREVERTAS_VIEWER_FLAT_MAP_H

#include "viewer/moving_blocks.h"
#include "viewer/recorded_frames.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QVariantList>

#include <limits>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace forevertas::viewer {

class RaceGeometry;

// The Simplified view's map (QML FlatMap): the render module's flat map
// (ftrm_flat_map_*), each triangle in its material's colour under a fixed
// light, as a few meshes. Loaded on a thread of its own while active, for
// the map at mapPath; kept while the map stays the same (mapKey: another
// replay of it loads nothing), and kept for the maps of keptMapKeys (the
// other tabs').
class FlatMap : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString packsDirectory READ packsDirectory WRITE setPacksDirectory NOTIFY sourceChanged)
    Q_PROPERTY(QString mapPath READ mapPath WRITE setMapPath NOTIFY sourceChanged)
    // as RenderModuleView's
    Q_PROPERTY(int mapWorld READ mapWorld WRITE setMapWorld NOTIFY sourceChanged)
    Q_PROPERTY(forevertas::viewer::RecordedFrames recordedFrames READ recordedFrames WRITE setRecordedFrames
                       NOTIFY sourceChanged)
    // The race time shown: the map's moving blocks are where they are then.
    Q_PROPERTY(double raceTimeMs READ raceTimeMs WRITE setRaceTimeMs NOTIFY raceTimeChanged)
    Q_PROPERTY(QString mapKey READ mapKey WRITE setMapKey NOTIFY sourceChanged)
    Q_PROPERTY(QStringList keptMapKeys READ keptMapKeys WRITE setKeptMapKeys NOTIFY sourceChanged)
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)
    // The render module can draw a flat map.
    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(bool loading READ loading NOTIFY stateChanged)
    // Why the map could not be loaded ("": it was, or it is loading).
    Q_PROPERTY(QString error READ error NOTIFY stateChanged)
    // [{geometry, translucent, doubleSided, motion}], opaque meshes first.
    Q_PROPERTY(QVariantList meshes READ meshes NOTIFY stateChanged)
    // The height of the map's water: where at least 90 % of its flat see-through surface is (glass and roofs have
    // theirs, far smaller). NaN: no such height.
    Q_PROPERTY(qreal waterY READ waterY NOTIFY stateChanged)
    // The optional car, in chassis coordinates; never part of the world/water batches.
    Q_PROPERTY(QVariantList vehicleMeshes READ vehicleMeshes NOTIFY stateChanged)

public:
    explicit FlatMap(QObject *parent = nullptr);
    ~FlatMap() override;

    QString packsDirectory() const { return packsDirectory_; }
    void setPacksDirectory(const QString &value);
    QString mapPath() const { return mapPath_; }
    void setMapPath(const QString &value);
    int mapWorld() const { return mapWorld_; }
    void setMapWorld(int value);
    RecordedFrames recordedFrames() const { return recordedFrames_; }
    void setRecordedFrames(const RecordedFrames &value);
    double raceTimeMs() const { return raceTimeMs_; }
    void setRaceTimeMs(double value);
    QString mapKey() const { return mapKey_; }
    void setMapKey(const QString &value);
    QStringList keptMapKeys() const { return keptMapKeys_; }
    void setKeptMapKeys(const QStringList &value);
    bool active() const { return active_; }
    void setActive(bool value);
    static bool available();
    bool loading() const { return loading_; }
    QString error() const { return error_; }
    QVariantList meshes() const { return meshes_; }
    qreal waterY() const { return waterY_; }
    QVariantList vehicleMeshes() const { return vehicleMeshes_; }

    // A mesh: interleaved position and RGBA (floats), the light applied.
    struct Mesh {
        QByteArray vertices;
        bool translucent = false;
        bool doubleSided = false;
        bool vehicle = false;
        int motion = 0;   // ftrm_flat_map_mesh_motion
        std::map<int, double> flatAreas;   // see-through surface lying flat: its area at each height (mm)
        float boundsMin[3] = {0.0f, 0.0f, 0.0f};
        float boundsMax[3] = {0.0f, 0.0f, 0.0f};
    };

signals:
    void raceTimeChanged();
    void sourceChanged();
    void activeChanged();
    void stateChanged();

private:
    // A map loaded: its meshes, kept while a tab shows it.
    struct Loaded {
        QString identity;
        std::vector<std::unique_ptr<RaceGeometry>> geometries;
        // The module's map, while blocks of it move, and each motion's number and place.
        std::shared_ptr<FtrmFlatMap> flat;
        std::vector<std::pair<int, std::unique_ptr<MovingBlockPlace>>> motions;
        QVariantList meshes;
        qreal waterY = std::numeric_limits<qreal>::quiet_NaN();
        QVariantList vehicleMeshes;
    };

    void sourceMayHaveChanged();
    void load();
    void loaded(quint64 generation, const QString &identity, std::vector<Mesh> meshes,
                std::shared_ptr<FtrmFlatMap> flat, const QString &error);
    void moveBlocks();
    QString identity(const QString &key) const;
    void letGo();

    QString packsDirectory_;
    QString mapPath_;
    int mapWorld_ = 0;   // FTRM_WORLD_GAME
    RecordedFrames recordedFrames_;
    double raceTimeMs_ = 0.0;
    QString mapKey_;
    QStringList keptMapKeys_;
    bool loadQueued_ = false;
    bool active_ = false;
    // the source of what is loaded (or loading)
    QString loadedKey_;
    quint64 generation_ = 0;
    // The loads running: the newest's, and older ones for a map no longer
    // wanted (each posts its result here at its end).
    std::vector<QPointer<QThread>> loaders_;
    bool loading_ = false;
    QString error_;
    std::vector<Loaded> loaded_;
    QVariantList meshes_;
    qreal waterY_ = std::numeric_limits<qreal>::quiet_NaN();
    QVariantList vehicleMeshes_;
};

}  // namespace forevertas::viewer

#endif
