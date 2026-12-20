#include "app/help_catalog.h"

#include "diagnostics/diagnostics_log.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QQuickItem>
#include <QQuickWindow>

#include <algorithm>

namespace forevertas::app {
namespace {

// A pointer move looks for its control at most this often.
constexpr qint64 kMoveIntervalMs = 40;
// entryAt's answer over the Help panel: keep what it shows.
constexpr char kHold[] = "\x01hold";

}  // namespace

HelpCatalog &HelpCatalog::Instance() {
    static HelpCatalog *catalog = new HelpCatalog();
    return *catalog;
}

HelpCatalog::HelpCatalog() { load(); }

void HelpCatalog::load() {
    QFile file(QStringLiteral(":/help/controls.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        diagnostics::Log("help: no explanations (%s)", qUtf8Printable(file.errorString()));
        return;
    }
    QJsonParseError error{};
    const QJsonObject entries = QJsonDocument::fromJson(file.readAll(), &error).object();
    if (error.error != QJsonParseError::NoError) {
        diagnostics::Log("help: the explanations do not read: %s at %d", qUtf8Printable(error.errorString()),
                         error.offset);
    }
    for (auto entry = entries.begin(); entry != entries.end(); ++entry) {
        entries_.insert(entry.key(), entry.value().toObject().toVariantMap());
    }
    // {"same": id}: another entry's explanation (a container shows what it holds)
    for (auto entry = entries_.begin(); entry != entries_.end(); ++entry) {
        const QString same = entry.value().value(QStringLiteral("same")).toString();
        if (!same.isEmpty() && entries_.contains(same)) entry.value() = entries_.value(same);
    }
}

QString HelpCatalog::title() const { return entries_.value(topic_).value(QStringLiteral("title")).toString(); }

QString HelpCatalog::text() const { return entries_.value(topic_).value(QStringLiteral("text")).toString(); }

QString HelpCatalog::manual() const { return entries_.value(topic_).value(QStringLiteral("manual")).toString(); }

void HelpCatalog::setHeld(bool held) {
    if (held == held_) return;
    held_ = held;
    emit heldChanged();
}

QVariantMap HelpCatalog::entry(const QString &id) const { return entries_.value(id); }

QVariantMap HelpCatalog::lookup(const QString &query) const {
    // Resolve only exact names and unique title matches. If several
    // controls share a label, defer to manual section search, never act.
    if (query.size() < 2) return {};
    QString bestId;
    QVariantMap best;
    bool ambiguous = false;
    int score = 0;
    for (auto item = entries_.cbegin(); item != entries_.cend(); ++item) {
        const auto title = item.value().value(QStringLiteral("title")).toString();
        int weight = 0;
        if (item.key().compare(query, Qt::CaseInsensitive) == 0) weight = 3;
        else if (title.compare(query, Qt::CaseInsensitive) == 0) weight = 2;
        else if (query.size() >= 4 && title.contains(query, Qt::CaseInsensitive)) weight = 1;
        if (!weight || weight < score) continue;
        if (weight == score && best != item.value()) { ambiguous = true; continue; }
        if (weight > score) ambiguous = false;
        else if (item.key() >= bestId) continue;
        score = weight;
        bestId = item.key();
        best = item.value();
    }
    if (ambiguous || best.isEmpty()) return {};
    best.insert(QStringLiteral("id"), bestId);
    return best;
}

void HelpCatalog::show(const QString &id) {
    if (!entries_.contains(id) || id == topic_) return;
    topic_ = id;
    emit topicChanged();
}

void HelpCatalog::watch(QQuickWindow *window) {
    if (window == nullptr || window == window_) return;
    if (window_ != nullptr) window_->removeEventFilter(this);
    window_ = window;
    window->installEventFilter(this);
    connect(window, &QQuickWindow::activeFocusItemChanged, this,
            [this] { if (window_ != nullptr) follow(window_->activeFocusItem()); });
    lastMove_.start();
}

// The entry of the topmost item at a point that has one (itself or a
// parent): items without one are seen through, and drop areas skipped.
QString HelpCatalog::entryAt(QQuickItem *item, const QPointF &scenePoint) const {
    if (item == nullptr || !item->isVisible() || item->opacity() <= 0.0) return {};
    // a drop area is invisible, over everything: never what the pointer is on
    if (item->inherits("QQuickDropArea")) return {};
    // the Help panel itself (helpHold): what it shows stays
    if (item->property("helpHold").toBool() && item->contains(item->mapFromScene(scenePoint)))
        return QString(kHold);
    QList<QQuickItem *> children = item->childItems();
    std::stable_sort(children.begin(), children.end(),
                     [](const QQuickItem *a, const QQuickItem *b) { return a->z() < b->z(); });
    for (auto child = children.crbegin(); child != children.crend(); ++child) {
        const QString found = entryAt(*child, scenePoint);
        if (!found.isEmpty()) return found;
    }
    return item->contains(item->mapFromScene(scenePoint)) ? entryOf(item) : QString();
}

QString HelpCatalog::entryOf(const QQuickItem *item) const {
    const QString help = item->property("helpId").toString();
    if (!help.isEmpty()) {
        if (entries_.contains(help)) return help;
        const qsizetype dot = help.indexOf(QLatin1Char('.'));
        const QString shared = QStringLiteral("any") + help.mid(dot);
        if (dot > 0 && entries_.contains(shared)) return shared;
    }
    return entries_.contains(item->objectName()) ? item->objectName() : QString();
}

// The item's entry, or its nearest parent's.
void HelpCatalog::follow(QQuickItem *item) {
    for (; item != nullptr; item = item->parentItem()) {
        const QString id = entryOf(item);
        if (!id.isEmpty()) return setTopic(id);
    }
}

void HelpCatalog::setTopic(const QString &id) {
    if (held_ || id == topic_) return;
    topic_ = id;
    emit topicChanged();
}

bool HelpCatalog::eventFilter(QObject *watched, QEvent *event) {
    if (watched == window_ && event->type() == QEvent::MouseMove && lastMove_.elapsed() >= kMoveIntervalMs) {
        lastMove_.restart();
        const auto *const move = static_cast<QMouseEvent *>(event);
        const QString id = entryAt(window_->contentItem(), move->scenePosition());
        if (!id.isEmpty() && id != QLatin1String(kHold)) setTopic(id);
    }
    return QObject::eventFilter(watched, event);
}

}  // namespace forevertas::app
