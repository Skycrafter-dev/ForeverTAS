#include "viewer/density.h"

namespace forevertas::viewer {

Density::Density(QObject *parent) : QQuickAttachedPropertyPropagator(parent) {
    initialize();
}

Density *Density::qmlAttachedProperties(QObject *object) {
    return new Density(object);
}

void Density::setCompact(bool value) {
    explicit_ = true;
    if (compact_ == value) return;
    compact_ = value;
    propagateCompact();
    emit compactChanged();
}

void Density::resetCompact() {
    if (!explicit_) return;
    explicit_ = false;
    auto *parent = qobject_cast<Density *>(attachedParent());
    inheritCompact(parent != nullptr && parent->compact());
}

void Density::inheritCompact(bool value) {
    if (explicit_ || compact_ == value) return;
    compact_ = value;
    propagateCompact();
    emit compactChanged();
}

void Density::propagateCompact() {
    const auto children = attachedChildren();
    for (QQuickAttachedPropertyPropagator *child : children) {
        if (auto *density = qobject_cast<Density *>(child)) density->inheritCompact(compact_);
    }
}

void Density::attachedParentChange(QQuickAttachedPropertyPropagator *newParent, QQuickAttachedPropertyPropagator *) {
    if (auto *parent = qobject_cast<Density *>(newParent)) inheritCompact(parent->compact());
}

}  // namespace forevertas::viewer
