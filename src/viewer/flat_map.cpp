#include "viewer/flat_map.h"

#include "diagnostics/diagnostics_log.h"
#include "viewer/race_geometry.h"
#include "viewer/render_module_library.h"
#include "viewer/return_freed_memory.h"
#include "viewer/viewer_shutdown.h"

#include <QElapsedTimer>
#include <QQmlEngine>
#include <QVariantMap>
#include <QVector3D>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>

namespace forevertas::viewer {
namespace {

// The fixed light (from above, a little to the side): a face's colour is
// its material's times kAmbient + kDirect * max(0, n . light).
constexpr std::array<float, 3> kLight{0.33f, 0.88f, 0.34f};
constexpr float kAmbient = 0.58f;
constexpr float kDirect = 0.42f;

// The module's colours are as the textures store them (sRGB); the scene
// takes linear ones (and encodes them for the screen).
float Linear(unsigned char value) {
    const float c = value / 255.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

struct Vertex {
    float x, y, z;
    float r, g, b, a;
};

// *moving: the module's map, when blocks of it move.
std::vector<FlatMap::Mesh> Load(const QString &packs, const QString &map, int mapWorld,
                                std::shared_ptr<FtrmFlatMap> *moving, QString *error) {
    const RenderModuleLibrary &library = LoadedRenderModule();
    std::vector<FlatMap::Mesh> meshes;
    std::array<char, 1024> message{};
    const auto create = library.flatMapCreateWithVehicle ? library.flatMapCreateWithVehicle : library.flatMapCreate;
    if (mapWorld != FTRM_WORLD_GAME && library.flatMapCreateInWorld == nullptr) {
        *error = TMUnlimiterMapUnsupported();
        return meshes;
    }
    FtrmFlatMap *flat = mapWorld != FTRM_WORLD_GAME
            ? library.flatMapCreateInWorld(packs.toUtf8().constData(), map.toUtf8().constData(),
                                           mapWorld, library.flatMapCreateWithVehicle != nullptr ? 1 : 0,
                                           message.data(), static_cast<int>(message.size()))
            : create(packs.toUtf8().constData(), map.toUtf8().constData(), message.data(),
                     static_cast<int>(message.size()));
    if (flat == nullptr) {
        *error = QString::fromUtf8(message.data());
        if (error->isEmpty()) *error = QObject::tr("The map could not be loaded.");
        if (const QString problem = GameFolderProblem(packs); !problem.isEmpty()) {
            diagnostics::Log("simplified view: %s", qUtf8Printable(*error));
            *error = problem;
        }
        return meshes;
    }
    const std::shared_ptr<FtrmFlatMap> kept(flat, library.flatMapDestroy);
    const float length = std::sqrt(kLight[0] * kLight[0] + kLight[1] * kLight[1] + kLight[2] * kLight[2]);
    const int count = library.flatMapMeshCount(flat);
    for (int index = 0; index < count; ++index) {
        const FtrmFlatVertex *vertices = nullptr;
        int vertexCount = 0;
        int flags = 0;
        if (!library.flatMapMesh(flat, index, &vertices, &vertexCount, &flags) || vertexCount <= 0) continue;
        FlatMap::Mesh mesh;
        mesh.translucent = (flags & FTRM_FLAT_TRANSLUCENT) != 0;
        mesh.doubleSided = (flags & FTRM_FLAT_DOUBLE_SIDED) != 0;
        mesh.vehicle = (flags & FTRM_FLAT_VEHICLE) != 0;
        if (library.flatMapMeshMotion != nullptr && library.flatMapMotion != nullptr) {
            mesh.motion = library.flatMapMeshMotion(flat, index);
        }
        if (mesh.motion != 0) *moving = kept;
        mesh.vertices.resize(static_cast<qsizetype>(vertexCount) * static_cast<qsizetype>(sizeof(Vertex)));
        auto *out = reinterpret_cast<Vertex *>(mesh.vertices.data());
        for (int a = 0; a < 3; ++a) {
            mesh.boundsMin[a] = vertices[0].position[a];
            mesh.boundsMax[a] = vertices[0].position[a];
        }
        for (int v = 0; v < vertexCount; ++v) {
            const FtrmFlatVertex &in = vertices[v];
            const float facing = (in.normal[0] * kLight[0] + in.normal[1] * kLight[1] + in.normal[2] * kLight[2]) /
                    length;
            const float shade = kAmbient + kDirect * std::max(0.0f, facing);
            out[v] = {in.position[0],
                      in.position[1],
                      in.position[2],
                      std::min(1.0f, Linear(in.color[0]) * shade),
                      std::min(1.0f, Linear(in.color[1]) * shade),
                      std::min(1.0f, Linear(in.color[2]) * shade),
                      in.color[3] / 255.0f};
            for (int a = 0; a < 3; ++a) {
                mesh.boundsMin[a] = std::min(mesh.boundsMin[a], in.position[a]);
                mesh.boundsMax[a] = std::max(mesh.boundsMax[a], in.position[a]);
            }
        }
        // Flat-map batches are grouped by translucency and sidedness, not by
        // material. A railing in the same batch does not stop horizontal water
        // from having a well-defined height. Ignore inclined/degenerate faces.
        if (mesh.translucent && !mesh.vehicle && mesh.motion == 0) for (int v = 0; v + 2 < vertexCount; v += 3) {
            const auto &a = out[v], &b = out[v + 1], &c = out[v + 2];
            const float lo = std::min({a.y,b.y,c.y}), hi = std::max({a.y,b.y,c.y});
            const float area2 = (b.x-a.x)*(c.z-a.z) - (b.z-a.z)*(c.x-a.x);
            if (hi-lo >= 0.003f || std::abs(area2) < 0.001f) continue;
            mesh.flatAreas[static_cast<int>(std::lround(lo * 1000.0f))] += std::abs(area2) * 0.5;
        }
        meshes.push_back(std::move(mesh));
    }
    // opaque first: see-through meshes blend over them
    std::stable_partition(meshes.begin(), meshes.end(), [](const FlatMap::Mesh &mesh) { return !mesh.translucent; });
    return meshes;
}

// FlatMap::waterY
qreal WaterHeight(const std::vector<FlatMap::Mesh> &meshes) {
    std::map<int, double> areas;
    double all = 0.0;
    for (const FlatMap::Mesh &mesh : meshes) {
        for (const auto &[height, area] : mesh.flatAreas) {
            areas[height] += area;
            all += area;
        }
    }
    // (one surface can round to two neighbouring heights: up to 3 mm above counts with it)
    for (const auto &[height, area] : areas) {
        double level = 0.0;
        for (auto at = areas.find(height); at != areas.end() && at->first <= height + 3; ++at) level += at->second;
        if (level >= 0.9 * all) return height / 1000.0;
    }
    return std::numeric_limits<qreal>::quiet_NaN();
}

}  // namespace

FlatMap::FlatMap(QObject *parent) : QObject(parent) {}

FlatMap::~FlatMap() {
    // (every load still running finishes; its result goes nowhere, as this is gone)
    for (const QPointer<QThread> &loader : loaders_) {
        if (loader != nullptr) loader->wait();
    }
}

bool FlatMap::available() {
    return LoadedRenderModule().loaded && LoadedRenderModule().flatMaps();
}

void FlatMap::setPacksDirectory(const QString &value) {
    if (value == packsDirectory_) return;
    packsDirectory_ = value;
    emit sourceChanged();
    sourceMayHaveChanged();
}

void FlatMap::setMapPath(const QString &value) {
    if (value == mapPath_) return;
    mapPath_ = value;
    emit sourceChanged();
    sourceMayHaveChanged();
}

void FlatMap::setMapWorld(int value) {
    if (value == mapWorld_) return;
    mapWorld_ = value;
    emit sourceChanged();
    sourceMayHaveChanged();
}

void FlatMap::setRecordedFrames(const RecordedFrames &value) {
    if (value == recordedFrames_) return;
    recordedFrames_ = value;
    emit sourceChanged();
    sourceMayHaveChanged();
    moveBlocks();
}

void FlatMap::setRaceTimeMs(double value) {
    if (value == raceTimeMs_) return;
    raceTimeMs_ = value;
    emit raceTimeChanged();
    moveBlocks();
}

// The shown map's moving blocks to where they are at the race time.
void FlatMap::moveBlocks() {
    if (!active_) return;
    for (const Loaded &map : loaded_) {
        if (map.identity != loadedKey_ || map.flat == nullptr) continue;
        const FtrmRecordedFrames frames = recordedFrames_.forModule();
        for (const auto &[number, motion] : map.motions) {
            float t[12];
            if (LoadedRenderModule().flatMapMotion(map.flat.get(), number, static_cast<int>(std::floor(raceTimeMs_)),
                                                   &frames, t) == 0) {
                continue;
            }
            motion->moveTo({{t[0], t[1], t[2]}, {t[3], t[4], t[5]}, {t[6], t[7], t[8]}, {t[9], t[10], t[11]}});
        }
    }
}

void FlatMap::setMapKey(const QString &value) {
    if (value == mapKey_) return;
    mapKey_ = value;
    emit sourceChanged();
    sourceMayHaveChanged();
}

void FlatMap::setKeptMapKeys(const QStringList &value) {
    if (value == keptMapKeys_) return;
    keptMapKeys_ = value;
    emit sourceChanged();
    letGo();
}

QString FlatMap::identity(const QString &key) const {
    return packsDirectory_ + QLatin1Char('\n') + key;
}

void FlatMap::sourceMayHaveChanged() {
    // The packs, the path and the key change one binding at a time.
    if (loadQueued_) return;
    loadQueued_ = true;
    QMetaObject::invokeMethod(this, [this] {
        loadQueued_ = false;
        load();
    }, Qt::QueuedConnection);
}

// The maps neither shown nor in a tab go.
void FlatMap::letGo() {
    QStringList kept{loadedKey_};
    for (const QString &key : keptMapKeys_) kept.push_back(identity(key));
    loaded_.erase(std::remove_if(loaded_.begin(), loaded_.end(),
                                 [&kept](const Loaded &map) { return !kept.contains(map.identity); }),
                  loaded_.end());
}

void FlatMap::setActive(bool value) {
    if (value == active_) return;
    active_ = value;
    emit activeChanged();
    load();
    moveBlocks();
}

void FlatMap::load() {
    const QString key = identity(mapKey_.isEmpty() ? mapPath_ : mapKey_);
    if (!active_ || !available() || packsDirectory_.isEmpty() || mapPath_.isEmpty() || key == loadedKey_ ||
        ViewerClosing()) return;
    // another map: shown at once when still loaded, else loaded
    loadedKey_ = key;
    const quint64 generation = ++generation_;
    error_.clear();
    for (const Loaded &map : loaded_) {
        if (map.identity != key) continue;
        meshes_ = map.meshes;
        waterY_ = map.waterY;
        vehicleMeshes_ = map.vehicleMeshes;
        loading_ = false;   // (a load still running is for another map)
        moveBlocks();
        emit stateChanged();
        letGo();
        return;
    }
    meshes_.clear();
    waterY_ = std::numeric_limits<qreal>::quiet_NaN();
    vehicleMeshes_.clear();
    emit stateChanged();
    letGo();
    const QString packs = packsDirectory_;
    const QString map = mapPath_;
    QThread *thread = QThread::create([this, generation, key, packs, map, mapWorld = mapWorld_,
                                       load = std::make_shared<ViewerMapLoad>()]() mutable {
        const std::shared_ptr<ViewerMapLoad> counted = std::move(load);   // (to the thread's end)
        QElapsedTimer timer;
        timer.start();
        QString error;
        std::shared_ptr<FtrmFlatMap> flat;
        std::vector<Mesh> meshes = Load(packs, map, mapWorld, &flat, &error);
        std::size_t triangles = 0u;
        for (const Mesh &mesh : meshes) triangles += static_cast<std::size_t>(mesh.vertices.size()) / sizeof(Vertex) / 3u;
        diagnostics::Log("simplified view: %s in %lld ms (%zu meshes, %zu triangles)%s%s",
                         error.isEmpty() ? "map loaded" : "map not loaded", static_cast<long long>(timer.elapsed()),
                         meshes.size(), triangles, error.isEmpty() ? "" : ": ", qUtf8Printable(error));
        QMetaObject::invokeMethod(
                this, [this, generation, key, meshes = std::move(meshes), flat = std::move(flat), error]() mutable {
                    loaded(generation, key, std::move(meshes), std::move(flat), error);
                },
                Qt::QueuedConnection);
    });
    loaders_.erase(std::remove_if(loaders_.begin(), loaders_.end(),
                                  [](const QPointer<QThread> &loader) { return loader.isNull(); }),
                   loaders_.end());
    loaders_.emplace_back(thread);
    loading_ = true;
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start(QThread::LowPriority);
    emit stateChanged();
}

void FlatMap::loaded(quint64 generation, const QString &identity, std::vector<Mesh> meshes,
                     std::shared_ptr<FtrmFlatMap> flat, const QString &error) {
    ReturnFreedMemoryAfterLoads();
    if (generation != generation_) return;   // (a newer map is loading)
    loading_ = false;
    error_ = error;
    meshes_.clear();
    waterY_ = std::numeric_limits<qreal>::quiet_NaN();
    vehicleMeshes_.clear();
    Loaded map;
    map.identity = identity;
    map.flat = std::move(flat);
    map.waterY = WaterHeight(meshes);
    for (Mesh &mesh : meshes) {
        auto geometry = std::make_unique<RaceGeometry>();
        QQmlEngine::setObjectOwnership(geometry.get(), QQmlEngine::CppOwnership);
        geometry->setMesh(std::move(mesh.vertices), static_cast<int>(sizeof(Vertex)),
                          QQuick3DGeometry::PrimitiveType::Triangles, true,
                          QVector3D(mesh.boundsMin[0], mesh.boundsMin[1], mesh.boundsMin[2]),
                          QVector3D(mesh.boundsMax[0], mesh.boundsMax[1], mesh.boundsMax[2]));
        QVariantMap item;
        item.insert(QStringLiteral("geometry"), QVariant::fromValue(static_cast<QObject *>(geometry.get())));
        item.insert(QStringLiteral("translucent"), mesh.translucent);
        item.insert(QStringLiteral("doubleSided"), mesh.doubleSided);
        if (mesh.motion != 0) {
            auto found = std::find_if(map.motions.begin(), map.motions.end(),
                                      [&mesh](const auto &motion) { return motion.first == mesh.motion; });
            if (found == map.motions.end()) {
                found = map.motions.emplace(map.motions.end(), mesh.motion, std::make_unique<MovingBlockPlace>());
                QQmlEngine::setObjectOwnership(found->second.get(), QQmlEngine::CppOwnership);
            }
            item.insert(QStringLiteral("motion"), QVariant::fromValue(static_cast<QObject *>(found->second.get())));
        }
        (mesh.vehicle ? map.vehicleMeshes : map.meshes).push_back(item);
        map.geometries.push_back(std::move(geometry));
    }
    meshes_ = map.meshes;
    waterY_ = map.waterY;
    vehicleMeshes_ = map.vehicleMeshes;
    if (error.isEmpty()) loaded_.push_back(std::move(map));
    moveBlocks();
    emit stateChanged();
}

}  // namespace forevertas::viewer
