#include "app/setup_store.h"

#include <QByteArray>
#include <QStringList>

namespace forevertas::app {

SetupStore::SetupStore(QObject *parent) : QObject(parent) {}

SetupStore::SetupStore(const QVariantMap &values, QObject *parent) : QObject(parent) {
    for (auto entry = values.cbegin(); entry != values.cend(); ++entry)
        values_.insert(entry.key(), Normalized(entry.value()));
}

QVariant SetupStore::Normalized(const QVariant &value) {
    if (value.typeId() == QMetaType::QByteArray) return QString::fromUtf8(value.toByteArray());
    return value;
}

QVariant SetupStore::value(const QString &key, const QVariant &fallback) const {
    return values_.value(key, fallback);
}

bool SetupStore::contains(const QString &key) const {
    return values_.contains(key);
}

void SetupStore::setValue(const QString &key, const QVariant &value) {
    const QVariant normalized = Normalized(value);
    const auto existing = values_.constFind(key);
    if (existing != values_.cend() && existing.value() == normalized &&
        existing.value().typeId() == normalized.typeId())
        return;
    values_.insert(key, normalized);
    ++revision_;
    emit changed();
}

void SetupStore::remove(const QString &key) {
    const QString prefix = key + QLatin1Char('/');
    bool removed = values_.remove(key) > 0;
    for (auto entry = values_.begin(); entry != values_.end();) {
        if (entry.key().startsWith(prefix)) {
            entry = values_.erase(entry);
            removed = true;
        } else {
            ++entry;
        }
    }
    if (!removed) return;
    ++revision_;
    emit changed();
}

void SetupStore::replace(const QVariantMap &values) {
    QVariantMap normalized;
    for (auto entry = values.cbegin(); entry != values.cend(); ++entry)
        normalized.insert(entry.key(), Normalized(entry.value()));
    if (normalized == values_) return;
    values_ = std::move(normalized);
    ++revision_;
    emit changed();
}

}  // namespace forevertas::app
