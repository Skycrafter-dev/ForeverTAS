#include "viewer/map_identity.h"

#include <QCryptographicHash>
#include <QtEndian>

#include <QHash>

#include <cstdint>
#include <cstring>
#include <mutex>

namespace forevertas::viewer {

namespace {

std::mutex legacyKeysLock;
QHash<QString, QString> legacyKeys;   // MapKey -> 0.3's key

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
    const std::lock_guard<std::mutex> hold(legacyKeysLock);
    return legacyKeys.value(mapKey);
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
    flush();
    QString key = QStringLiteral("map-sha256:") + QString::fromLatin1(hash.result().toHex());
    const QString legacy = CollisionPositionsKey(scene);
    {
        const std::lock_guard<std::mutex> hold(legacyKeysLock);
        legacyKeys.insert(key, legacy);
    }
    return key;
}

}  // namespace forevertas::viewer
