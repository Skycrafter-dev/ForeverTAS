#ifndef FOREVERTAS_APP_HELP_CATALOG_H
#define FOREVERTAS_APP_HELP_CATALOG_H

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QPointF>
#include <QString>
#include <QVariantMap>

class QQuickItem;
class QQuickWindow;

namespace forevertas::app {

// What each control does, in plain words (QML: Help): the Help panel shows
// the entry of the control under the pointer or being edited. Entries live in
// :/help/controls.json, keyed by a control's helpId (a setting's
// "component.key"; "any.key" serves every component's key without its own
// entry) or else its objectName: {title, text (Markdown), manual
// ("chapter#section", optional)}, or {same: id} for another entry's. A
// control without an entry shows its nearest parent's.
class HelpCatalog : public QObject {
    Q_OBJECT
    // The control explained ("" none yet), and its entry.
    Q_PROPERTY(QString topic READ topic NOTIFY topicChanged)
    Q_PROPERTY(QString title READ title NOTIFY topicChanged)
    Q_PROPERTY(QString text READ text NOTIFY topicChanged)
    Q_PROPERTY(QString manual READ manual NOTIFY topicChanged)
    // While true the topic stays (the Help panel itself is being read).
    Q_PROPERTY(bool held READ held WRITE setHeld NOTIFY heldChanged)

public:
    static HelpCatalog &Instance();

    QString topic() const { return topic_; }
    QString title() const;
    QString text() const;
    QString manual() const;
    bool held() const { return held_; }
    void setHeld(bool held);

    // Follows the pointer and the focus in a window.
    Q_INVOKABLE void watch(QQuickWindow *window);
    // An entry by its id: {title, text, manual}; {} without one.
    Q_INVOKABLE QVariantMap entry(const QString &id) const;
    // Read-only topic resolution. Does not move the pointer/focus help.
    QVariantMap lookup(const QString &query) const;
    Q_INVOKABLE bool has(const QString &id) const { return entries_.contains(id); }
    // Shows an entry (a control's id) as if it were pointed at.
    Q_INVOKABLE void show(const QString &id);

signals:
    void topicChanged();
    void heldChanged();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    HelpCatalog();
    void load();
    void follow(QQuickItem *item);
    // The entry an item has ("" none).
    QString entryOf(const QQuickItem *item) const;
    QString entryAt(QQuickItem *item, const QPointF &scenePoint) const;
    void setTopic(const QString &id);

    QHash<QString, QVariantMap> entries_;
    QString topic_;
    bool held_ = false;
    QPointer<QQuickWindow> window_;
    QElapsedTimer lastMove_;
};

}  // namespace forevertas::app

#endif
