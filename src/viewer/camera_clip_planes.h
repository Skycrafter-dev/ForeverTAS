#ifndef FOREVERTAS_VIEWER_CAMERA_CLIP_PLANES_H
#define FOREVERTAS_VIEWER_CAMERA_CLIP_PLANES_H

#include <QVector3D>

namespace forevertas::viewer {

struct CameraClipPlanes {
    float nearPlane = 0.1f;
    float farPlane = 1000.0f;
};

// Near and far planes that keep the whole scene (its bounds) in view from
// the camera, with as much depth precision near the camera as that allows.
CameraClipPlanes CalculateCameraClipPlanes(const QVector3D &cameraPosition,
                                           float cameraDistance,
                                           const QVector3D &boundsMin,
                                           const QVector3D &boundsMax);

}  // namespace forevertas::viewer

#endif
