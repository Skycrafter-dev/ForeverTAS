#ifndef FOREVERTAS_VIEWER_FLAT_MAP_H
#define FOREVERTAS_VIEWER_FLAT_MAP_H

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QVariantList>

#include <memory>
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
    Q_PROPERTY(QString mapKey READ mapKey WRITE setMapKey NOTIFY sourceChanged)
    Q_PROPERTY(QStringList keptMapKeys READ keptMapKeys WRITE setKeptMapKeys NOTIFY sourceChanged)
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)
    // The render module can draw a flat map.
    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(bool loading READ loading NOTIFY stateChanged)
    // Why the map could not be loaded ("": it was, or it is loading).
    Q_PROPERTY(QString error READ error NOTIFY stateChanged)
    // [{geometry, translucent, doubleSided, planarMinY, planarMaxY}], opaque meshes first.
    Q_PROPERTY(QVariantList meshes READ meshes NOTIFY stateChanged)

public:
    explicit FlatMap(QObject *parent = nullptr);
    ~FlatMap() override;

    QString packsDirectory() const { return packsDirectory_; }
    void setPacksDirectory(const QString &value);
    QString mapPath() const { return mapPath_; }
    void setMapPath(const QString &value);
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

    // A mesh: interleaved position and RGBA (floats), the light applied.
    struct Mesh {
        QByteArray vertices;
        bool translucent = false;
        bool doubleSided = false;
        bool hasPlane = false;
        float planarMinY = 0.0f, planarMaxY = 0.0f;
        float boundsMin[3] = {0.0f, 0.0f, 0.0f};
        float boundsMax[3] = {0.0f, 0.0f, 0.0f};
    };

signals:
    void sourceChanged();
    void activeChanged();
    void stateChanged();

private:
    // A map loaded: its meshes, kept while a tab shows it.
    struct Loaded {
        QString identity;
        std::vector<std::unique_ptr<RaceGeometry>> geometries;
        QVariantList meshes;
    };

    void sourceMayHaveChanged();
    void load();
    void loaded(quint64 generation, const QString &identity, std::vector<Mesh> meshes, const QString &error);
    QString identity(const QString &key) const;
    void letGo();

    QString packsDirectory_;
    QString mapPath_;
    QString mapKey_;
    QStringList keptMapKeys_;
    bool loadQueued_ = false;
    bool active_ = false;
    // the source of what is loaded (or loading)
    QString loadedKey_;
    quint64 generation_ = 0;
    QPointer<QThread> loader_;
    bool loading_ = false;
    QString error_;
    std::vector<Loaded> loaded_;
    QVariantList meshes_;
};

}  // namespace forevertas::viewer

#endif
