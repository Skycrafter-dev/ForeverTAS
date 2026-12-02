#include "viewer/camera_clip_planes.h"
#include "viewer/race_geometry.h"

#include <QGuiApplication>

#include <array>
#include <cstdint>
#include <iostream>

namespace {

bool Check(bool condition, const char *message) {
    if (!condition) {
        std::cerr << message << '\n';
    }
    return condition;
}

bool TestClipPlanes() {
    using forevertas::viewer::CalculateCameraClipPlanes;
    const auto closeCamera = CalculateCameraClipPlanes(
            {0.0f, 2.0f, 30.0f}, 30.0f, {-100.0f, -10.0f, -150.0f},
            {100.0f, 80.0f, 150.0f});
    const auto farCamera = CalculateCameraClipPlanes(
            {0.0f, 2.0f, 300.0f}, 300.0f, {-100.0f, -10.0f, -150.0f},
            {100.0f, 80.0f, 150.0f});
    const auto enclosingSky = CalculateCameraClipPlanes(
            {0.0f, 2.0f, 3.0f}, 3.0f, {-28000.0f, -15000.0f, -28000.0f},
            {29000.0f, 15000.0f, 29000.0f});
    bool okay =
            Check(closeCamera.nearPlane >= 0.1f &&
                          closeCamera.farPlane > closeCamera.nearPlane &&
                          closeCamera.farPlane < 5000.0f,
                  "camera clip planes retained a forced 5000-unit far plane");
    okay &= Check(farCamera.nearPlane > closeCamera.nearPlane &&
                          farCamera.farPlane > closeCamera.farPlane,
                  "camera clip planes did not respond to camera distance");
    okay &= Check(enclosingSky.farPlane > 5000.0f &&
                          enclosingSky.nearPlane < 1.0f &&
                          enclosingSky.farPlane / enclosingSky.nearPlane <=
                                  50001.0f,
                  "enclosing sky bounds made close camera use unusable planes");
    return okay;
}

bool TestIndexedGeometry() {
    constexpr int FloatCount = 17;
    std::array<float, FloatCount * 3> vertices{};
    vertices[0] = 0.0f;
    vertices[1] = 0.0f;
    vertices[2] = 0.0f;
    vertices[FloatCount] = 1.0f;
    vertices[FloatCount + 1] = 0.0f;
    vertices[FloatCount + 2] = 0.0f;
    vertices[FloatCount * 2] = 0.0f;
    vertices[FloatCount * 2 + 1] = 1.0f;
    vertices[FloatCount * 2 + 2] = 0.0f;
    const std::array<std::uint32_t, 3> indices{{0u, 1u, 2u}};

    forevertas::viewer::RaceGeometry geometry;
    geometry.setIndexedMesh(
            QByteArray(reinterpret_cast<const char *>(vertices.data()),
                       static_cast<qsizetype>(sizeof(vertices))),
            QByteArray(reinterpret_cast<const char *>(indices.data()),
                       static_cast<qsizetype>(sizeof(indices))),
            FloatCount * static_cast<int>(sizeof(float)),
            true,
            true,
            true,
            true,
            true,
            {0.0f, 0.0f, 0.0f},
            {1.0f, 1.0f, 0.0f},
            {{0, 3}});
    bool okay = Check(geometry.indexData().size() ==
                              static_cast<qsizetype>(sizeof(indices)),
                      "indexed geometry did not retain its index buffer");
    okay &= Check(geometry.attributeCount() == 7,
                  "indexed geometry did not expose every vertex attribute");
    constexpr std::array<QQuick3DGeometry::Attribute::Semantic, 7> semantics{{
            QQuick3DGeometry::Attribute::IndexSemantic,
            QQuick3DGeometry::Attribute::PositionSemantic,
            QQuick3DGeometry::Attribute::NormalSemantic,
            QQuick3DGeometry::Attribute::TangentSemantic,
            QQuick3DGeometry::Attribute::TexCoord0Semantic,
            QQuick3DGeometry::Attribute::TexCoord1Semantic,
            QQuick3DGeometry::Attribute::ColorSemantic}};
    constexpr std::array<int, 7> offsets{{
            0,
            0,
            3 * static_cast<int>(sizeof(float)),
            6 * static_cast<int>(sizeof(float)),
            9 * static_cast<int>(sizeof(float)),
            11 * static_cast<int>(sizeof(float)),
            13 * static_cast<int>(sizeof(float))}};
    constexpr std::array<QQuick3DGeometry::Attribute::ComponentType, 7>
            componentTypes{{
                    QQuick3DGeometry::Attribute::U32Type,
                    QQuick3DGeometry::Attribute::F32Type,
                    QQuick3DGeometry::Attribute::F32Type,
                    QQuick3DGeometry::Attribute::F32Type,
                    QQuick3DGeometry::Attribute::F32Type,
                    QQuick3DGeometry::Attribute::F32Type,
                    QQuick3DGeometry::Attribute::F32Type}};
    okay &= Check(geometry.stride() ==
                          FloatCount * static_cast<int>(sizeof(float)),
                  "indexed geometry stride was incorrect");
    for (int index = 0; index < geometry.attributeCount(); ++index) {
        const QQuick3DGeometry::Attribute attribute =
                geometry.attribute(index);
        okay &= Check(
                attribute.semantic == semantics[static_cast<std::size_t>(index)] &&
                        attribute.offset ==
                                offsets[static_cast<std::size_t>(index)] &&
                        attribute.componentType ==
                                componentTypes[static_cast<std::size_t>(index)],
                "indexed geometry attribute layout was incorrect");
    }
    okay &= Check(geometry.subsetCount() == 1 &&
                          geometry.subsetOffset(0) == 0 &&
                          geometry.subsetCount(0) == 3,
                  "indexed geometry subset was incorrect");
    geometry.clearMesh();
    okay &= Check(geometry.vertexData().isEmpty() &&
                          geometry.indexData().isEmpty(),
                  "geometry cleanup retained stale buffers");
    return okay;
}

}  // namespace

int main(int argc, char **argv) {
    QGuiApplication application(argc, argv);
    bool okay = TestClipPlanes();
    okay &= TestIndexedGeometry();
    return okay ? 0 : 1;
}
