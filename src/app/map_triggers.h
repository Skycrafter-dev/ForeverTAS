#ifndef FOREVERTAS_APP_MAP_TRIGGERS_H
#define FOREVERTAS_APP_MAP_TRIGGERS_H

#include <QByteArray>
#include <QHash>
#include <QMetaObject>
#include <QObject>
#include <QString>
#include <QVariant>

#include "conditions/condition_program.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <utility>
#include <vector>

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

// The name of another open tab whose target is the trigger of that id, "" when
// none is: removing it would move that tab's target to another trigger.
using TriggerUser = std::function<QString(const QString &id)>;

// A list put back by Undo or Redo keeps the triggers another tab's target
// uses, moved there from the list `now` it replaces; `kept` gets each one's
// name and that tab. One put back under a name kept gets a number, as the
// conditions go by the names. False, nothing changed, when they don't all fit
// in `most`.
template <typename Target>
bool KeepUsedTriggers(std::vector<Target> &now, std::vector<Target> &restored, std::size_t most,
                      const TriggerUser &user, std::vector<std::pair<QString, QString>> &kept) {
    if (!user) return true;
    std::vector<std::size_t> used;
    for (std::size_t index = 0; index < now.size(); ++index) {
        const QString &id = now[index].id;
        if (std::any_of(restored.begin(), restored.end(), [&id](const Target &other) { return other.id == id; })) continue;
        const QString tab = user(id);
        if (tab.isEmpty()) continue;
        used.push_back(index);
        kept.emplace_back(now[index].name, tab);
    }
    if (used.empty()) return true;
    const std::size_t asked = restored.size();
    if (asked + used.size() > most) return false;
    for (const std::size_t index : used) restored.push_back(std::move(now[index]));
    const auto taken = [&restored](const QString &name, std::size_t except) {
        for (std::size_t index = 0; index < restored.size(); ++index)
            if (index != except && restored[index].name.compare(name, Qt::CaseInsensitive) == 0) return true;
        return false;
    };
    for (std::size_t index = 0; index < asked; ++index) {
        const QString name = restored[index].name;
        for (int number = 2; taken(restored[index].name, index); ++number)
            restored[index].name = name + QStringLiteral(" %1").arg(number);
    }
    return true;
}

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
