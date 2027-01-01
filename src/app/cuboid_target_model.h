#ifndef FOREVERTAS_APP_CUBOID_TARGET_MODEL_H
#define FOREVERTAS_APP_CUBOID_TARGET_MODEL_H

#include "app/map_triggers.h"

#include <QAbstractListModel>
#include <QDeadlineTimer>
#include <QQuaternion>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QVector3D>

#include <vector>

namespace forevertas::app {

class SetupStore;

class CuboidTargetModel final : public QAbstractListModel {
    Q_OBJECT

    Q_PROPERTY(QVariantList targets READ targets NOTIFY targetsChanged)
    Q_PROPERTY(int count READ count NOTIFY targetsChanged)
    Q_PROPERTY(int maximumCount READ maximumCount CONSTANT)
    Q_PROPERTY(bool editingEnabled READ editingEnabled NOTIFY
                       editingEnabledChanged)
    Q_PROPERTY(int selectedIndex READ selectedIndex NOTIFY
                       selectedTargetChanged)
    Q_PROPERTY(QVariantMap selectedTarget READ selectedTarget NOTIFY
                       selectedTargetChanged)
    // The one being edited (the Triggers panel, the race view's handles),
    // not necessarily the one the target uses (selected).
    Q_PROPERTY(int editedIndex READ editedIndex NOTIFY editedTargetChanged)
    Q_PROPERTY(QVariantMap editedTarget READ editedTarget NOTIFY editedTargetChanged)

public:
    enum Role {
        IdRole = Qt::UserRole + 1,
        NameRole,
        CenterRole,
        SizeRole,
        CenterXRole,
        CenterYRole,
        CenterZRole,
        SizeXRole,
        SizeYRole,
        SizeZRole,
        SelectedRole,
        RotationRole,
    };

    explicit CuboidTargetModel(
            SetupStore &store,
            const QVariantMap &legacySettings = {},
            QObject *parent = nullptr);
    ~CuboidTargetModel() override;
    // The shapes again from the setup (after it was replaced); legacySettings
    // as for the constructor.
    void reload(const QVariantMap &legacySettings);
    // Its list from that map's triggers from now on (MapTriggers), the
    // selection from the tab's setup; legacySettings as for reload.
    void useMap(SetupStore &map, const QVariantMap &legacySettings);


    QVariantList targets() const;
    int count() const;
    int maximumCount() const;
    bool editingEnabled() const;
    int selectedIndex() const;
    QVariantMap selectedTarget() const;
    int editedIndex() const;
    QVariantMap editedTarget() const;
    Q_INVOKABLE bool editTarget(int index);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE int addTarget(double centerX,
                              double centerY,
                              double centerZ);
    Q_INVOKABLE int duplicateSelected();
    Q_INVOKABLE bool removeTarget(int index);
    Q_INVOKABLE bool selectTarget(int index);
    Q_INVOKABLE bool setName(int index, const QString &name);
    Q_INVOKABLE bool setCenterComponent(int index,
                                        const QString &axis,
                                        const QString &value);
    Q_INVOKABLE bool setSizeComponent(int index,
                                      const QString &axis,
                                      const QString &value);
    Q_INVOKABLE bool translateSelected(double x, double y, double z);
    Q_INVOKABLE bool moveSelectedTo(double x, double y, double z);
    Q_INVOKABLE bool resizeSelected(const QString &axis, double delta);
    // Its yaw, pitch or roll in degrees, as a car pose's.
    Q_INVOKABLE bool setAngle(int index, const QString &angle, const QString &degrees);
    Q_INVOKABLE bool rotateSelectedTo(const QQuaternion &rotation);
    Q_INVOKABLE bool restoreTargets(const QVariantList &snapshot);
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

private:
    struct Target {
        QString id;
        QString name;
        QVector3D center;
        QVector3D size;
        // degrees
        double yaw = 0.0;
        double pitch = 0.0;
        double roll = 0.0;
    };

    static QVariantMap ToVariantMap(const Target &target, bool selected);
    static bool ParseFinite(const QString &value, double *result);
    static QQuaternion Rotation(const Target &target);
    static int AxisIndex(const QString &axis);
    QString nextDefaultName() const;
    void load(const QVariantMap &legacySettings);
    mutable TriggerListStore store_;
    TriggerUser usedElsewhere_;
    QVariantMap legacySettings_;
    void persist();
    void schedulePersist();
    void notifyTargetChanged(int index);

    std::vector<Target> targets_;
    QTimer persistenceTimer_;
    QDeadlineTimer persistenceDeadline_;
    int selectedIndex_ = 0;
    int editedIndex_ = 0;
    bool editingEnabled_ = true;
};

}  // namespace forevertas::app

#endif
