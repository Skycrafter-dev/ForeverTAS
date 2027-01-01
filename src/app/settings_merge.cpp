#include "app/settings_merge.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <initializer_list>
#include <optional>
#include <utility>

namespace forevertas::app {
namespace {

QJsonValue Merge(const QJsonValue &known, const QJsonValue &mine, const QJsonValue &theirs);

enum class EntryKey { Id, Name, Whole };

EntryKey KeyOf(std::initializer_list<QJsonArray> lists) {
    bool ids = true;
    bool names = true;
    for (const QJsonArray &list : lists) {
        for (const QJsonValue &entry : list) {
            const QJsonObject object = entry.toObject();
            ids &= !object.value(QStringLiteral("id")).toString().isEmpty();
            names &= !object.value(QStringLiteral("name")).toString().isEmpty();
        }
    }
    return ids ? EntryKey::Id : names ? EntryKey::Name : EntryKey::Whole;
}

bool Same(EntryKey key, const QJsonValue &a, const QJsonValue &b) {
    if (key == EntryKey::Whole) return a == b;
    const QJsonObject left = a.toObject();
    const QJsonObject right = b.toObject();
    if (key == EntryKey::Id) return left.value(QStringLiteral("id")) == right.value(QStringLiteral("id"));
    return left.value(QStringLiteral("kind")) == right.value(QStringLiteral("kind")) &&
            left.value(QStringLiteral("name")).toString().compare(right.value(QStringLiteral("name")).toString(),
                                                                  Qt::CaseInsensitive) == 0;
}

std::optional<QJsonValue> Find(EntryKey key, const QJsonArray &list, const QJsonValue &entry) {
    for (const QJsonValue &candidate : list)
        if (Same(key, candidate, entry)) return candidate;
    return std::nullopt;
}

QJsonArray MergeLists(const QJsonArray &known, const QJsonArray &mine, const QJsonArray &theirs) {
    const EntryKey key = KeyOf({known, mine, theirs});
    QJsonArray merged;
    for (const QJsonValue &entry : mine) {
        const std::optional<QJsonValue> before = Find(key, known, entry);
        if (!before || *before != entry) {
            merged.append(entry);   // new or changed here
        } else if (const std::optional<QJsonValue> now = Find(key, theirs, entry)) {
            merged.append(*now);    // (the other may have changed it)
        }                           // else removed by the other
    }
    for (const QJsonValue &entry : theirs)
        if (!Find(key, mine, entry) && !Find(key, known, entry)) merged.append(entry);
    return merged;
}

bool Holds(const QJsonValue &value) {
    return (value.isArray() && !value.toArray().isEmpty()) || (value.isObject() && !value.toObject().isEmpty());
}

QJsonValue MergeObjects(const QJsonValue &known, const QJsonValue &mine, const QJsonValue &theirs) {
    const QJsonObject before = known.toObject();
    const QJsonObject here = mine.toObject();
    const QJsonObject there = theirs.toObject();
    QStringList keys = here.keys() + there.keys();
    keys.removeDuplicates();
    QJsonObject merged;
    bool holds = false;
    for (const QString &key : std::as_const(keys)) {
        const QJsonValue a = here.value(key);
        const QJsonValue b = there.value(key);
        const bool container = a.isArray() || a.isObject() || b.isArray() || b.isObject();
        // the whole object is gone on one side: its plain values (a format,
        // a version) are the other's, not removed one by one
        QJsonValue value = container || (!mine.isUndefined() && !theirs.isUndefined())
                ? Merge(before.value(key), a, b) : theirs.isUndefined() ? a : b;
        if (value.isUndefined() && theirs.isUndefined() && a.isArray()) value = QJsonArray();
        if (!value.isUndefined()) merged.insert(key, value);
        holds |= Holds(value);
    }
    if (mine.isUndefined() && !holds) return QJsonValue(QJsonValue::Undefined);
    return merged;
}

QJsonValue Merge(const QJsonValue &known, const QJsonValue &mine, const QJsonValue &theirs) {
    if (theirs == known) return mine;
    if (mine == known) return theirs;
    const auto all = [&](auto is) {
        for (const QJsonValue *value : {&known, &mine, &theirs})
            if (!value->isUndefined() && !is(*value)) return false;
        return true;
    };
    if (all([](const QJsonValue &value) { return value.isArray(); }))
        return MergeLists(known.toArray(), mine.toArray(), theirs.toArray());
    if (all([](const QJsonValue &value) { return value.isObject(); })) return MergeObjects(known, mine, theirs);
    return mine;
}

// nullopt: a text that is not JSON.
std::optional<QJsonValue> Parse(const QVariant &value) {
    const QByteArray text = value.toByteArray();
    if (!value.isValid() || text.isEmpty()) return QJsonValue(QJsonValue::Undefined);
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(text, &error);
    if (error.error != QJsonParseError::NoError) return std::nullopt;
    return document.isArray() ? QJsonValue(document.array()) : QJsonValue(document.object());
}

bool IsText(const QVariant &value) {
    return !value.isValid() || value.typeId() == QMetaType::QString || value.typeId() == QMetaType::QByteArray;
}

}  // namespace

QVariant MergeSetting(const QVariant &known, const QVariant &mine, const QVariant &theirs) {
    if (theirs == known) return mine;
    if (mine == known) return theirs;
    if (known.typeId() == QMetaType::QStringList || mine.typeId() == QMetaType::QStringList ||
        theirs.typeId() == QMetaType::QStringList) {
        // (the settings' file gives a list of one back as a text)
        const QStringList before = known.toStringList();
        const QStringList here = mine.toStringList();
        const QStringList there = theirs.toStringList();
        QStringList merged;
        for (const QString &entry : here)
            if (!before.contains(entry) || there.contains(entry)) merged.append(entry);
        for (const QString &entry : there)
            if (!here.contains(entry) && !before.contains(entry)) merged.append(entry);
        return merged;
    }
    if (!IsText(known) || !IsText(mine) || !IsText(theirs)) return mine;
    const std::optional<QJsonValue> before = Parse(known);
    const std::optional<QJsonValue> here = Parse(mine);
    const std::optional<QJsonValue> there = Parse(theirs);
    if (!here || !there) return mine;
    const QJsonValue merged = Merge(before.value_or(QJsonValue(QJsonValue::Undefined)), *here, *there);
    if (merged.isUndefined()) return {};
    if (merged == *here) return mine;
    const QByteArray text = (merged.isArray() ? QJsonDocument(merged.toArray()) : QJsonDocument(merged.toObject()))
                                    .toJson(QJsonDocument::Compact);
    const QVariant &like = mine.isValid() ? mine : theirs;
    return like.typeId() == QMetaType::QString ? QVariant(QString::fromUtf8(text)) : QVariant(text);
}

}  // namespace forevertas::app
