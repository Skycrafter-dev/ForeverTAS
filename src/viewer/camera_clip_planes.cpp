#include "viewer/camera_clip_planes.h"

#include <algorithm>

namespace forevertas::viewer {

CameraClipPlanes CalculateCameraClipPlanes(const QVector3D &cameraPosition,
                                           float cameraDistance,
                                           const QVector3D &boundsMin,
                                           const QVector3D &boundsMax) {
    float farthest = 0.0f;
    for (int corner = 0; corner < 8; ++corner) {
        const QVector3D point((corner & 1) != 0 ? boundsMax.x() : boundsMin.x(),
                              (corner & 2) != 0 ? boundsMax.y() : boundsMin.y(),
                              (corner & 4) != 0 ? boundsMax.z()
                                                : boundsMin.z());
        farthest = std::max(farthest, cameraPosition.distanceToPoint(point));
    }

    const QVector3D nearestPoint(
            std::clamp(cameraPosition.x(), boundsMin.x(), boundsMax.x()),
            std::clamp(cameraPosition.y(), boundsMin.y(), boundsMax.y()),
            std::clamp(cameraPosition.z(), boundsMin.z(), boundsMax.z()));
    const float nearest = cameraPosition.distanceToPoint(nearestPoint);
    const float distance = std::max(0.0f, cameraDistance);
    const float margin = std::max(2.0f, distance * 0.05f);
    const float farPlane = std::max(25.0f, farthest + margin);
    float nearPlane = std::max({0.1f, distance * 0.01f, farPlane / 50000.0f});
    if (nearest > 0.0f) {
        nearPlane = std::min(nearPlane, nearest * 0.5f);
        nearPlane = std::max(0.05f, nearPlane);
    }
    nearPlane = std::min(nearPlane, farPlane * 0.25f);
    return {nearPlane, farPlane};
}

}  // namespace forevertas::viewer
