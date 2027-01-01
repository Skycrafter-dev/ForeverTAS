#include "viewer/map_identity.h"

#include <QCryptographicHash>
#include <QtEndian>

#include <QHash>

#include <forevervalidator/experimental/challenge_content.h>

#include <cstdint>
#include <cstring>
#include <mutex>

namespace forevertas::viewer {

namespace {

// MapKey -> 0.3's key. Never destroyed: a map is identified on a background
// thread that the program does not wait for, and may still be here while the
// program exits.
std::mutex &LegacyKeysLock() {
    static auto *const lock = new std::mutex;
    return *lock;
}
QHash<QString, QString> &LegacyKeys() {
    static auto *const keys = new QHash<QString, QString>;
    return *keys;
}

// 0.3's key: the collision triangles' positions.
QString CollisionPositionsKey(const forevervalidator::experimental::PhysicsSandboxSceneView &scene) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray chunk;
    chunk.reserve(64 * 1024);
    const auto appendU32 = [&hash, &chunk](std::uint32_t value) {
        const quint32 bigEndian = qToBigEndian(static_cast<quint32>(value));
        chunk.append(reinterpret_cast<const char *>(&bigEndian), sizeof(bigEndian));
        if (chunk.size() >= 64 * 1024) {
            hash.addData(QByteArrayView(chunk));
            chunk.clear();
        }
    };
    const auto appendVector = [&appendU32](const forevervalidator::Vector3 &vector) {
        for (const float value : {vector.x, vector.y, vector.z}) {
            std::uint32_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            appendU32(bits);
        }
    };
    const std::uint64_t count = scene.collisionTriangles.size();
    appendU32(static_cast<std::uint32_t>(count >> 32u));
    appendU32(static_cast<std::uint32_t>(count));
    for (const auto &triangle : scene.collisionTriangles) {
        appendVector(triangle.a);
        appendVector(triangle.b);
        appendVector(triangle.c);
    }
    hash.addData(QByteArrayView(chunk));
    return QStringLiteral("collision-sha256:") + QString::fromLatin1(hash.result().toHex());
}

}  // namespace

QString LegacyMapKey(const QString &mapKey) {
    const std::lock_guard<std::mutex> hold(LegacyKeysLock());
    return LegacyKeys().value(mapKey);
}

QString MapKey(const forevervalidator::experimental::PhysicsSandboxSceneView &scene) {
    using namespace forevervalidator::experimental;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray chunk;
    chunk.reserve(64 * 1024);
    const auto flush = [&hash, &chunk]() {
        if (!chunk.isEmpty()) {
            hash.addData(QByteArrayView(chunk));
            chunk.clear();
        }
    };
    const auto appendU32 = [&chunk, &flush](std::uint32_t value) {
        const quint32 bigEndian = qToBigEndian(static_cast<quint32>(value));
        chunk.append(reinterpret_cast<const char *>(&bigEndian), sizeof(bigEndian));
        if (chunk.size() >= 64 * 1024) flush();
    };
    const auto appendCount = [&appendU32](std::uint64_t count) {
        appendU32(static_cast<std::uint32_t>(count >> 32u));
        appendU32(static_cast<std::uint32_t>(count));
    };
    const auto appendFloat = [&appendU32](float value) {
        std::uint32_t bits = 0;
        static_assert(sizeof(bits) == sizeof(value));
        std::memcpy(&bits, &value, sizeof(bits));
        appendU32(bits);
    };
    const auto appendVector = [&appendFloat](const forevervalidator::Vector3 &vector) {
        appendFloat(vector.x);
        appendFloat(vector.y);
        appendFloat(vector.z);
    };
    const auto appendTriangle = [&](const PhysicsSandboxCollisionTriangle &triangle) {
        appendVector(triangle.a);
        appendVector(triangle.b);
        appendVector(triangle.c);
        appendU32(triangle.material);
    };

    appendCount(scene.collisionTriangles.size());
    for (const PhysicsSandboxCollisionTriangle &triangle : scene.collisionTriangles) appendTriangle(triangle);
    appendCount(scene.checkpointTriggers.size());
    for (const PhysicsSandboxCheckpointTrigger &trigger : scene.checkpointTriggers) {
        appendU32(static_cast<std::uint32_t>(trigger.role));
        appendU32(trigger.checkpointSlot);
        appendCount(trigger.triangles.size());
        for (const PhysicsSandboxCollisionTriangle &triangle : trigger.triangles) appendTriangle(triangle);
    }
    appendCount(scene.carEllipsoids.size());
    for (const PhysicsSandboxEllipsoid &ellipsoid : scene.carEllipsoids) {
        appendFloat(ellipsoid.rotationX);
        appendFloat(ellipsoid.rotationY);
        appendFloat(ellipsoid.rotationZ);
        appendFloat(ellipsoid.rotationW);
        appendVector(ellipsoid.position);
        appendVector(ellipsoid.radii);
    }
    const PhysicsSandboxRaceRules &rules = scene.raceRules;
    appendU32(static_cast<std::uint32_t>(rules.mapEnvironment));
    appendU32(static_cast<std::uint32_t>(rules.decorationEnvironment));
    appendU32(static_cast<std::uint32_t>(rules.vehicleModel));
    appendU32(static_cast<std::uint32_t>(rules.playMode));
    appendU32(rules.lapRace ? 1u : 0u);
    appendU32(rules.requiredLaps);
    appendU32(rules.stuntsTimeLimitMs);
    if (rules.carChanges != 0u) {
        appendU32(static_cast<std::uint32_t>(rules.carChanges));
        appendU32(static_cast<std::uint32_t>(rules.carChanges >> 32u));
    }
    if (!scene.blockMotions.empty()) {
        // What moves, and how.
        appendU32(scene.blockClockWaitsForStart ? 1u : 0u);
        for (const PhysicsSandboxBlockMotion &motion : scene.blockMotions) {
            appendU32(motion.wave);
            appendCount(motion.keys.size());
            for (const PhysicsSandboxBlockMotion::Key &key : motion.keys) {
                appendU32(key.timeMs);
                appendVector(key.position);
                appendVector(key.angles);
            }
            for (const PhysicsSandboxTransform &place : {motion.blockTransform, motion.restTransform}) {
                appendVector(place.basisX);
                appendVector(place.basisY);
                appendVector(place.basisZ);
                appendVector(place.translation);
            }
        }
        for (const PhysicsSandboxCollisionTriangle &triangle : scene.collisionTriangles) {
            appendU32(static_cast<std::uint32_t>(triangle.blockMotion));
        }
        for (const PhysicsSandboxCheckpointTrigger &trigger : scene.checkpointTriggers) {
            appendU32(static_cast<std::uint32_t>(trigger.blockMotion));
        }
    }
    flush();
    QString key = QStringLiteral("map-sha256:") + QString::fromLatin1(hash.result().toHex());
    const QString legacy = CollisionPositionsKey(scene);
    {
        const std::lock_guard<std::mutex> hold(LegacyKeysLock());
        LegacyKeys().insert(key, legacy);
    }
    return key;
}

QString MapLookKey(const QString &mapKey, forevervalidator::ByteView file) {
    using namespace forevervalidator::experimental;
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(mapKey.toUtf8());
    // The map as written back from what it holds: the same for every replay of
    // it. (A saved map gets a new UID: signs and textures changed show in it.)
    const auto content = ReadScenarioContent(file);
    const forevervalidator::AssetBytes challenge =
            content ? WriteChallengeGbx(content.Value().challenge) : forevervalidator::AssetBytes{};
    if (!challenge.empty()) {
        hash.addData(QByteArrayView(reinterpret_cast<const char *>(challenge.data()),
                                    static_cast<qsizetype>(challenge.size())));
    } else {
        // (content it cannot describe: the file itself)
        hash.addData(QByteArrayView(reinterpret_cast<const char *>(file.data), static_cast<qsizetype>(file.size)));
    }
    return QStringLiteral("look-sha256:") + QString::fromLatin1(hash.result().toHex());
}

}  // namespace forevertas::viewer
