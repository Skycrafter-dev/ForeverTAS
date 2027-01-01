#ifndef FOREVERTAS_VIEWER_MOVING_BLOCKS_H
#define FOREVERTAS_VIEWER_MOVING_BLOCKS_H

#include <forevervalidator/experimental/physics_sandbox.h>

#include <QObject>
#include <QQuaternion>
#include <QVector3D>

namespace forevertas::viewer {

// Where a block that moves (TMUnlimiter 2.0) is at the race time shown: the
// position and rotation its meshes' Models take.
class MovingBlockPlace : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVector3D position READ position NOTIFY moved)
    Q_PROPERTY(QQuaternion rotation READ rotation NOTIFY moved)

public:
    using QObject::QObject;

    QVector3D position() const { return position_; }
    QQuaternion rotation() const { return rotation_; }
    void moveTo(const QVector3D &position, const QQuaternion &rotation);
    // From the map's place to where the motion has it.
    void moveTo(const forevervalidator::experimental::PhysicsSandboxTransform &transform);
    QVector3D map(const QVector3D &point) const { return rotation_.rotatedVector(point) + position_; }

signals:
    void moved();

private:
    QVector3D position_;
    QQuaternion rotation_;
};

}  // namespace forevertas::viewer

#endif
