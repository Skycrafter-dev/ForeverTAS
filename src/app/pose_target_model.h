#ifndef FOREVERTAS_APP_POSE_TARGET_MODEL_H
#define FOREVERTAS_APP_POSE_TARGET_MODEL_H

#include "app/map_triggers.h"

#include <QObject>
#include <QQuaternion>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QVector3D>

#include <optional>
#include <vector>

namespace forevertas::app {

class SetupStore;

class PoseTargetModel final : public QObject {
    Q_OBJECT

    Q_PROPERTY(QVariantList targets READ targets NOTIFY targetsChanged)
    Q_PROPERTY(int count READ count NOTIFY targetsChanged)
    Q_PROPERTY(int maximumCount READ maximumCount CONSTANT)
    Q_PROPERTY(int selectedIndex READ selectedIndex NOTIFY
                       selectedTargetChanged)
    Q_PROPERTY(QVariantMap selectedTarget READ selectedTarget NOTIFY
                       selectedTargetChanged)
    // The one being edited (the Triggers panel, the race view's handles),
    // not necessarily the one the target uses (selected).
    Q_PROPERTY(int editedIndex READ editedIndex NOTIFY editedTargetChanged)
    Q_PROPERTY(QVariantMap editedTarget READ editedTarget NOTIFY editedTargetChanged)
    Q_PROPERTY(bool editingEnabled READ editingEnabled NOTIFY
                       editingEnabledChanged)
    // The car's collision shapes at rest (the viewer's carEllipsoids: each
    // its position, rotation, radii and wheel, 0-3 or -1), for a wheel kept
    // on a point.
    Q_PROPERTY(QVariantList carShapes READ carShapes WRITE setCarShapes NOTIFY carShapesChanged)
    Q_PROPERTY(bool wheelsKnown READ wheelsKnown NOTIFY carShapesChanged)

public:
    explicit PoseTargetModel(
            SetupStore &store,
            const QVariantMap &legacySettings = {},
            QObject *parent = nullptr);
    // The shapes again from the setup (after it was replaced); legacySettings
    // as for the constructor.
    void reload(const QVariantMap &legacySettings);
    // Its list from that map's triggers from now on (MapTriggers), the
    // selection from the tab's setup; legacySettings as for reload.
    void useMap(SetupStore &map, const QVariantMap &legacySettings);

    QVariantList targets() const;
    int count() const;
    int maximumCount() const;
    int selectedIndex() const;
    QVariantMap selectedTarget() const;
    int editedIndex() const;
    QVariantMap editedTarget() const;
    Q_INVOKABLE bool editTarget(int index);
    bool editingEnabled() const;

    Q_INVOKABLE int addTarget(double x,
                              double y,
                              double z,
                              const QQuaternion &rotation);
    Q_INVOKABLE int duplicateSelected();
    Q_INVOKABLE bool removeTarget(int index);
    Q_INVOKABLE bool selectTarget(int index);
    Q_INVOKABLE bool setName(int index, const QString &name);
    Q_INVOKABLE bool setPositionComponent(int index,
                                          const QString &axis,
                                          const QString &value);
    Q_INVOKABLE bool setRotationComponent(int index,
                                          const QString &axis,
                                          const QString &value);
    Q_INVOKABLE bool translateSelected(double x, double y, double z);
    Q_INVOKABLE bool moveSelectedTo(double x,
                                    double y,
                                    double z,
                                    const QQuaternion &rotation);
    // The selected pose's position alone, or its rotation alone.
    Q_INVOKABLE bool moveSelectedPositionTo(double x, double y, double z);
    Q_INVOKABLE bool turnSelectedTo(const QQuaternion &rotation);
    Q_INVOKABLE bool rotateSelected(const QString &axis,
                                    double degrees);
    Q_INVOKABLE bool restoreTargets(const QVariantList &snapshot);
    // A wheel (0 front left, 1 front right, 2 back left, 3 back right; -1
    // none) kept on a point: where its lowest point is now, and from then
    // on the angles turn the car about it. The point can be typed.
    Q_INVOKABLE bool keepWheelOnPoint(int wheel);
    Q_INVOKABLE bool placeLockedWheelOnVertex(const QString &targetId, int wheel, const QVector3D &point);
    Q_INVOKABLE bool setWheelPointComponent(int index, const QString &axis, const QString &value);

    QVariantList carShapes() const { return carShapes_; }
    void setCarShapes(const QVariantList &shapes);
    bool wheelsKnown() const;
    void setEditingEnabled(bool enabled);
    // Which other tab's target a trigger is: that one is not removed.
    void setUsedElsewhere(TriggerUser user) { usedElsewhere_ = std::move(user); }

signals:
    void targetsChanged();
    void selectedTargetChanged();
    void editedTargetChanged();
    void editingEnabledChanged();
    // Not removed: the target of that tab uses it.
    void removalRefused(const QString &name, const QString &tab);
    void carShapesChanged();

private:
    struct Target {
        QString id;
        QString name;
        QVector3D position;
        float yawDegrees = 0.0F;
        float pitchDegrees = 0.0F;
        float rollDegrees = 0.0F;
        // a wheel kept on a point (-1: none): the position follows the angles
        int wheel = -1;
        QVector3D wheelPoint;
    };
    // The wheel's lowest point (straight down) from the car's position, at
    // that rotation; nothing without its shape.
    std::optional<QVector3D> WheelOffset(int wheel, const QQuaternion &rotation) const;
    // The car placed for its kept wheel to touch its point.
    void placeOnWheel(Target &target) const;

    static QVariantMap ToVariantMap(const Target &target, bool selected);
    static bool ParseFinite(const QString &value, double *result);
    static int PositionAxisIndex(const QString &axis);
    static float NormalizeDegrees(double degrees);
    static QQuaternion Rotation(const Target &target);
    QString nextDefaultName() const;
    void load(const QVariantMap &legacySettings);
    mutable TriggerListStore store_;
    TriggerUser usedElsewhere_;
    QVariantMap legacySettings_;
    void persist() const;
    void notifyTargetChanged(int index);

    std::vector<Target> targets_;
    int selectedIndex_ = 0;
    int editedIndex_ = 0;
    bool editingEnabled_ = true;
    QVariantList carShapes_;
};

}  // namespace forevertas::app

#endif
