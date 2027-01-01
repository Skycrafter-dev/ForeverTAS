#include "viewer/moving_blocks.h"

namespace forevertas::viewer {

void MovingBlockPlace::moveTo(const QVector3D &position, const QQuaternion &rotation) {
    if (position == position_ && rotation == rotation_) return;
    position_ = position;
    rotation_ = rotation;
    emit moved();
}

void MovingBlockPlace::moveTo(const forevervalidator::experimental::PhysicsSandboxTransform &transform) {
    const auto &x = transform.basisX, &y = transform.basisY, &z = transform.basisZ, &t = transform.translation;
    const float rows[9] = {x.x, y.x, z.x, x.y, y.y, z.y, x.z, y.z, z.z};
    moveTo(QVector3D(t.x, t.y, t.z), QQuaternion::fromRotationMatrix(QMatrix3x3(rows)));
}

}  // namespace forevertas::viewer
