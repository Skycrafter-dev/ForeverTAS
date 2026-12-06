#include "app/panel_wheel_redirector.h"

#include <QEvent>
#include <QQuickWindow>
#include <QVariant>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

namespace forevertas::app {
namespace {

bool ScenePointIsVisibleInItem(QQuickItem *item,
                               const QPointF &scenePosition) {
    if (item == nullptr || !item->isVisible() || !item->isEnabled() ||
        !item->contains(item->mapFromScene(scenePosition))) {
        return false;
    }
    for (QQuickItem *ancestor = item->parentItem(); ancestor != nullptr;
         ancestor = ancestor->parentItem()) {
        if (!ancestor->isVisible() || !ancestor->isEnabled()) {
            return false;
        }
        if (ancestor->clip() &&
            !ancestor->contains(ancestor->mapFromScene(scenePosition))) {
            return false;
        }
    }
    return true;
}

QQuickItem *ScrollableFlickableAt(QQuickItem *item,
                                  QQuickItem *outerFlickable,
                                  const QPointF &scenePosition) {
    if (item == nullptr || !item->isVisible() || !item->isEnabled()) {
        return nullptr;
    }

    for (QQuickItem *child : item->childItems()) {
        if (QQuickItem *const nested = ScrollableFlickableAt(
                    child, outerFlickable, scenePosition)) {
            return nested;
        }
    }

    const QMetaObject *const metaObject = item->metaObject();
    const bool flickable =
            metaObject->indexOfProperty("contentY") >= 0 &&
            metaObject->indexOfProperty("contentHeight") >= 0 &&
            metaObject->indexOfProperty("interactive") >= 0;
    if (flickable && item != outerFlickable &&
        item->property("interactive").toBool() &&
        item->property("contentHeight").toDouble() > item->height() + 0.5 &&
        ScenePointIsVisibleInItem(item, scenePosition)) {
        return item;
    }
    return nullptr;
}

// The deepest visible item under a scene point, front to back by z: what
// the pointer is over. The popup overlay only counts while it shows a popup.
QQuickItem *TopmostItemAt(QQuickItem *item, const QPointF &scenePosition) {
    QList<QQuickItem *> children = item->childItems();
    std::stable_sort(children.begin(), children.end(),
                     [](const QQuickItem *a, const QQuickItem *b) {
                         return a->z() < b->z();
                     });
    for (auto it = children.crbegin(); it != children.crend(); ++it) {
        QQuickItem *const child = *it;
        if (!child->isVisible() || child->opacity() <= 0.0) {
            continue;
        }
        if (child->inherits("QQuickOverlay")) {
            const QList<QQuickItem *> popups = child->childItems();
            if (std::none_of(popups.cbegin(), popups.cend(),
                             [](const QQuickItem *popup) {
                                 return popup->isVisible();
                             })) {
                continue;
            }
        }
        if (child->clip() &&
            !child->contains(child->mapFromScene(scenePosition))) {
            continue;
        }
        if (QQuickItem *const deeper = TopmostItemAt(child, scenePosition)) {
            return deeper;
        }
        // A drop area only takes drags, and an overlay that says so
        // (pointerTransparent: the guided run's) nothing: the wheel goes
        // through them to what is under them, unless something they show
        // covers it.
        if (child->inherits("QQuickDropArea") || child->property("pointerTransparent").toBool()) {
            continue;
        }
        if (child->contains(child->mapFromScene(scenePosition))) {
            return child;
        }
    }
    return nullptr;
}

}  // namespace

PanelWheelRedirector::PanelWheelRedirector(QQuickItem *parent)
    : QQuickItem(parent) {
    setAcceptedMouseButtons(Qt::NoButton);
}

PanelWheelRedirector::~PanelWheelRedirector() {
    setFilteredWindow(nullptr);
}

QQuickItem *PanelWheelRedirector::flickable() const noexcept {
    return flickable_;
}

void PanelWheelRedirector::setFlickable(QQuickItem *value) {
    if (flickable_ == value) return;
    flickable_ = value;
    emit flickableChanged();
}

bool PanelWheelRedirector::blocking() const noexcept {
    return true;
}

void PanelWheelRedirector::itemChange(ItemChange change,
                                      const ItemChangeData &data) {
    QQuickItem::itemChange(change, data);
    if (change == ItemSceneChange) {
        setFilteredWindow(data.window);
    }
}

bool PanelWheelRedirector::eventFilter(QObject *watched, QEvent *event) {
    if (watched != filteredWindow_ || event->type() != QEvent::Wheel ||
        !isVisible() || flickable_ == nullptr || filteredWindow_ == nullptr) {
        return false;
    }

    auto *const wheel = static_cast<QWheelEvent *>(event);
    const QPointF local = mapFromScene(wheel->position());
    if (!contains(local)) return false;
    // Panels can overlap: leave the wheel to whatever covers this one.
    QQuickItem *const pointed =
            TopmostItemAt(filteredWindow_->contentItem(), wheel->position());
    if (pointed != nullptr && pointed != parentItem() &&
        !parentItem()->isAncestorOf(pointed)) {
        return false;
    }

    double deltaY = static_cast<double>(wheel->pixelDelta().y()) * 2.5;
    if (deltaY == 0.0) {
        deltaY = static_cast<double>(wheel->angleDelta().y());
    }
    if (deltaY == 0.0) return false;

    // The list under the pointer scrolls; at its end, the panel goes on.
    const auto scroll = [deltaY](QQuickItem *target) {
        const double contentHeight = target->property("contentHeight").toDouble();
        const double maximum = std::max(0.0, contentHeight - target->height());
        const double current = target->property("contentY").toDouble();
        const double next = std::clamp(current - deltaY, 0.0, maximum);
        if (next == current) return false;
        target->setProperty("contentY", next);
        return true;
    };
    QQuickItem *const nested = ScrollableFlickableAt(
            parentItem(), flickable_, wheel->position());
    if (nested == nullptr || !scroll(nested)) scroll(flickable_.data());
    wheel->accept();
    return true;
}

void PanelWheelRedirector::setFilteredWindow(QQuickWindow *window) {
    if (filteredWindow_ == window) return;
    if (filteredWindow_ != nullptr) {
        filteredWindow_->removeEventFilter(this);
    }
    filteredWindow_ = window;
    if (filteredWindow_ != nullptr) {
        filteredWindow_->installEventFilter(this);
    }
}

}  // namespace forevertas::app
