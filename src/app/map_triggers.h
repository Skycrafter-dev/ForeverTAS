#ifndef FOREVERTAS_APP_MAP_TRIGGERS_H
#define FOREVERTAS_APP_MAP_TRIGGERS_H

#include <QByteArray>
#include <QHash>
#include <QMetaObject>
#include <QObject>
#include <QString>
#include <QVariant>

#include "conditions/condition_program.h"

namespace forevertas::app {

class SetupStore;

// A map's triggers (its boxes, shapes and car poses), shared by every tab on
// the map and kept with the app's settings ("triggers/<map key>/..."). The
// boxes', shapes' and poses' models keep their lists here; which one a tab's
// target uses stays in the tab's setup.
class MapTriggers final {
public:
    // The map's store, the same object for every caller; "" (no map yet) is
    // one that is not kept.
    static SetupStore &Store(const QString &mapKey);
    // Its boxes, shapes and poses as the conditions name them (inside(box1)).
    static ConditionTriggers ForConditions(const QString &mapKey);
};

// What a model of triggers saves, {version, selectedId, targets: [{id, name,
// ...}]} under one key: the list in the map's store, the selection in the
// tab's setup. A tab's setup from before kept its own list: the first read
// moves those items to the map (ones the map has, by id, are left; a name
// the map has gets a number).
class TriggerListStore final : public QObject {
    Q_OBJECT

public:
    TriggerListStore(SetupStore &tab, QObject *parent = nullptr);

    // The map whose triggers these are, from now on.
    void useMap(SetupStore &map);
    QVariant value(const QString &key) const;
    void setValue(const QString &key, const QVariant &value);

signals:
    // Another tab on the map changed the list.
    void changedElsewhere();

private:
    SetupStore &tab_;
    SetupStore *map_ = nullptr;
    QMetaObject::Connection watch_;
    // what this one wrote last, per key (its own writes are not news)
    mutable QHash<QString, QByteArray> written_;
};

}  // namespace forevertas::app

#endif
