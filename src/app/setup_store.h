#ifndef FOREVERTAS_APP_SETUP_STORE_H
#define FOREVERTAS_APP_SETUP_STORE_H

#include <QObject>
#include <QString>
#include <QVariant>
#include <QVariantMap>

namespace forevertas::app {

// A tab's setup as keys and values (docs/TABS.md): the passes, the target and
// its shapes, the conditions, the search and its settings, the physics and
// autorestart. The search controller and its models read and write it as
// they would the app's settings; the tab saves it with the tabs, and "Save to
// TAS" copies it as the TAS's default setup. Byte arrays are kept as text, so
// that the whole store is plain JSON.
class SetupStore final : public QObject {
    Q_OBJECT

public:
    explicit SetupStore(QObject *parent = nullptr);
    explicit SetupStore(const QVariantMap &values, QObject *parent = nullptr);

    QVariant value(const QString &key, const QVariant &fallback = {}) const;
    bool contains(const QString &key) const;
    void setValue(const QString &key, const QVariant &value);
    // the key and every key under it ("a" removes "a/b" too)
    void remove(const QString &key);

    QVariantMap values() const { return values_; }
    // Monotonic even when an edit restores an earlier value.
    quint64 revision() const { return revision_; }
    // Everything at once (a TAS's default setup, a settings code).
    void replace(const QVariantMap &values);

signals:
    // Any value changed (saving waits a moment for more).
    void changed();

private:
    static QVariant Normalized(const QVariant &value);
    quint64 revision_ = 0;
    QVariantMap values_;
};

}  // namespace forevertas::app

#endif
