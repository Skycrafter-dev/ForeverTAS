#ifndef FOREVERTAS_VIEWER_TARGET_READOUT_H
#define FOREVERTAS_VIEWER_TARGET_READOUT_H

#include <QObject>
#include <QQuaternion>
#include <QVariantMap>
#include <QVector3D>

namespace forevertas::viewer {

class RaceViewerController;

// What the race view's target overlay (EvaluationOverlay.qml) reads out about
// the evaluation target: its best moment along the selected run, where the
// car stands now, and the shapes it is drawn from. The run's frames stay in
// the viewer; its math follows the search's evaluators.
//
// A request: {targetId, settings (the target's), evaluationMaximum,
// evaluationStartMs, horizonMs, pose (the selected pose target), cuboid (the
// selected box), custom (the selected custom volume)}.
class TargetReadout : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject *viewer READ viewer WRITE setViewer NOTIFY viewerChanged)

public:
    explicit TargetReadout(QObject *parent = nullptr);

    QObject *viewer() const;
    void setViewer(QObject *viewer);

    // Along the selected run: {label, event (a sample or null), score?}.
    Q_INVOKABLE QVariantMap summary(const QVariantMap &request) const;
    // Where the car at `position` stands, in words ("" for targets without).
    Q_INVOKABLE QString now(const QVariantMap &request, const QVector3D &position,
                            const QQuaternion &rotation, const QVector3D &velocity) const;
    // The Point target's point; the Velocity target's direction seen from a
    // position (towards its point, or the fixed one).
    Q_INVOKABLE QVector3D point(const QVariantMap &settings) const;
    Q_INVOKABLE QVector3D direction(const QVariantMap &settings, const QVector3D &from) const;

signals:
    void viewerChanged();

private:
    RaceViewerController *viewer_ = nullptr;
};

}  // namespace forevertas::viewer

#endif
