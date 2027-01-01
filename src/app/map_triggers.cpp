#include "app/map_triggers.h"

#include "app/app_settings.h"
#include "app/setup_store.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QSet>

#include <memory>

namespace forevertas::app {

namespace {

QString Prefix(const QString &mapKey) {
    return QStringLiteral("triggers/") + mapKey + QLatin1Char('/');
}

}  // namespace

SetupStore &MapTriggers::Store(const QString &mapKey) {
    static QHash<QString, std::shared_ptr<SetupStore>> stores;
    std::shared_ptr<SetupStore> &store = stores[mapKey];
    if (store != nullptr) return *store;
    if (mapKey.isEmpty()) {
        store = std::make_shared<SetupStore>();
        return *store;
    }
    AppSettings &settings = AppSettings::Instance();
    const QString prefix = Prefix(mapKey);
    QVariantMap values;
    for (const QString &key : settings.keys(prefix)) values.insert(key.mid(prefix.size()), settings.value(key));
    store = std::make_shared<SetupStore>(values);
    SetupStore *const kept = store.get();
    QObject::connect(kept, &SetupStore::changed, kept, [kept, prefix] {
        AppSettings &settings = AppSettings::Instance();
        const QVariantMap now = kept->values();
        for (const QString &key : settings.keys(prefix)) {
            if (!now.contains(key.mid(prefix.size()))) settings.setShared(key, {});
        }
        for (auto entry = now.cbegin(); entry != now.cend(); ++entry) settings.setShared(prefix + entry.key(), entry.value());
    });
    return *store;
}

ConditionTriggers MapTriggers::ForConditions(const QString &mapKey) {
    if (mapKey.isEmpty()) return {};
    const SetupStore &store = Store(mapKey);
    const auto list = [&store](const char *key) {
        return QJsonDocument::fromJson(store.value(QLatin1String(key)).toByteArray())
                .object()
                .value(QStringLiteral("targets"))
                .toArray();
    };
    const auto three = [](const QJsonValue &value, double *x, double *y, double *z) {
        const QJsonArray array = value.toArray();
        *x = array.at(0).toDouble();
        *y = array.at(1).toDouble();
        *z = array.at(2).toDouble();
    };
    ConditionTriggers triggers;
    for (const QJsonValue &value : list("targets/cuboids")) {
        ConditionTrigger box;
        box.kind = ConditionTrigger::Kind::Box;
        box.name = value[QStringLiteral("name")].toString().toStdString();
        three(value[QStringLiteral("center")], &box.x, &box.y, &box.z);
        three(value[QStringLiteral("size")], &box.sizeX, &box.sizeY, &box.sizeZ);
        three(value[QStringLiteral("angles")], &box.yawDegrees, &box.pitchDegrees, &box.rollDegrees);
        triggers.push_back(std::move(box));
    }
    for (const QJsonValue &value : list("targets/customVolumes")) {
        ConditionTrigger shape;
        shape.kind = ConditionTrigger::Kind::Shape;
        shape.name = value[QStringLiteral("name")].toString().toStdString();
        three(value[QStringLiteral("origin")], &shape.x, &shape.y, &shape.z);
        const QString plane = value[QStringLiteral("plane")].toString();
        shape.plane = plane == QStringLiteral("xy") ? 0 : plane == QStringLiteral("xz") ? 1 : 2;
        shape.depth = value[QStringLiteral("depth")].toDouble();
        for (const QJsonValue &corner : value[QStringLiteral("vertices")].toArray())
            shape.polygon.emplace_back(corner[0].toDouble(), corner[1].toDouble());
        if (shape.polygon.size() >= 3u) triggers.push_back(std::move(shape));
    }
    for (const QJsonValue &value : list("targets/poses")) {
        ConditionTrigger pose;
        pose.kind = ConditionTrigger::Kind::Pose;
        pose.name = value[QStringLiteral("name")].toString().toStdString();
        three(value[QStringLiteral("position")], &pose.x, &pose.y, &pose.z);
        triggers.push_back(std::move(pose));
    }
    return triggers;
}

TriggerListStore::TriggerListStore(SetupStore &tab, QObject *parent) : QObject(parent), tab_(tab) {}

void TriggerListStore::useMap(SetupStore &map) {
    if (map_ == &map) return;
    disconnect(watch_);
    map_ = &map;
    written_.clear();
    watch_ = connect(map_, &SetupStore::changed, this, [this] {
        for (auto seen = written_.cbegin(); seen != written_.cend(); ++seen) {
            if (map_->value(seen.key()).toByteArray() != seen.value()) {
                emit changedElsewhere();
                return;
            }
        }
    });
}

QVariant TriggerListStore::value(const QString &key) const {
    // no map yet: the tab's own (a list from before stays there until a map takes it)
    if (map_ == nullptr) return tab_.value(key);
    const auto read = [](const QVariant &value) { return QJsonDocument::fromJson(value.toByteArray()).object(); };
    QJsonObject list = read(map_->value(key));
    QJsonObject tab = read(tab_.value(key));
    if (tab.contains(QStringLiteral("targets"))) {
        QJsonArray items = list.value(QStringLiteral("targets")).toArray();
        QSet<QString> ids;
        QSet<QString> names;
        for (const QJsonValue &item : items) {
            ids.insert(item[QStringLiteral("id")].toString());
            names.insert(item[QStringLiteral("name")].toString().toLower());
        }
        for (const QJsonValue &value : tab.value(QStringLiteral("targets")).toArray()) {
            QJsonObject item = value.toObject();
            if (ids.contains(item[QStringLiteral("id")].toString())) continue;
            const QString name = item[QStringLiteral("name")].toString();
            QString free = name;
            for (int number = 2; names.contains(free.toLower()); ++number) free = name + QStringLiteral(" %1").arg(number);
            item[QStringLiteral("name")] = free;
            names.insert(free.toLower());
            items.append(item);
        }
        list[QStringLiteral("version")] = tab.value(QStringLiteral("version"));
        list[QStringLiteral("targets")] = items;
        const QByteArray bytes = QJsonDocument(list).toJson(QJsonDocument::Compact);
        written_.insert(key, bytes);
        map_->setValue(key, bytes);
        tab.remove(QStringLiteral("targets"));
        tab_.setValue(key, QJsonDocument(tab).toJson(QJsonDocument::Compact));
    }
    // the names they had by default before, as the conditions name them now
    static const QHash<QString, std::pair<QString, QString>> renamed{
            {QStringLiteral("targets/cuboids"), {QStringLiteral("Cuboid "), QStringLiteral("Box ")}},
            {QStringLiteral("targets/customVolumes"), {QStringLiteral("Custom volume "), QStringLiteral("Shape ")}},
            {QStringLiteral("targets/poses"), {QStringLiteral("Car pose "), QStringLiteral("Pose ")}}};
    if (const auto rename = renamed.constFind(key); rename != renamed.cend()) {
        QJsonArray items = list.value(QStringLiteral("targets")).toArray();
        QSet<QString> names;
        for (const QJsonValue &item : items) names.insert(item[QStringLiteral("name")].toString().toLower());
        bool changed = false;
        for (qsizetype index = 0; index < items.size(); ++index) {
            QJsonObject item = items.at(index).toObject();
            const QString name = item[QStringLiteral("name")].toString();
            bool number = false;
            if (!name.startsWith(rename->first)) continue;
            name.mid(rename->first.size()).toInt(&number);
            const QString now = rename->second + name.mid(rename->first.size());
            if (!number || names.contains(now.toLower())) continue;
            names.insert(now.toLower());
            item[QStringLiteral("name")] = now;
            items[index] = item;
            changed = true;
        }
        if (changed) {
            list[QStringLiteral("targets")] = items;
            QJsonObject saved = list;
            saved.remove(QStringLiteral("selectedId"));
            const QByteArray bytes = QJsonDocument(saved).toJson(QJsonDocument::Compact);
            written_.insert(key, bytes);
            map_->setValue(key, bytes);
        }
    }
    written_.insert(key, map_->value(key).toByteArray());
    if (list.isEmpty()) return {};
    list[QStringLiteral("selectedId")] = tab.value(QStringLiteral("selectedId"));
    return QJsonDocument(list).toJson(QJsonDocument::Compact);
}

void TriggerListStore::setValue(const QString &key, const QVariant &value) {
    if (map_ == nullptr) return;
    const QJsonObject all = QJsonDocument::fromJson(value.toByteArray()).object();
    const QJsonObject list{{QStringLiteral("version"), all.value(QStringLiteral("version"))},
                           {QStringLiteral("targets"), all.value(QStringLiteral("targets"))}};
    const QByteArray bytes = QJsonDocument(list).toJson(QJsonDocument::Compact);
    written_.insert(key, bytes);
    map_->setValue(key, bytes);
    tab_.setValue(key, QJsonDocument(QJsonObject{{QStringLiteral("version"), all.value(QStringLiteral("version"))},
                                                 {QStringLiteral("selectedId"), all.value(QStringLiteral("selectedId"))}})
                               .toJson(QJsonDocument::Compact));
}

}  // namespace forevertas::app
