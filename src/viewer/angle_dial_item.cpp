#include "viewer/angle_dial_item.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>

#include <cmath>

namespace forevertas::viewer {

namespace {

// The car as seen from each side, in a 40 x 40 box around (20, 20), nose up
// (above), nose right (side), facing out (front).
QPainterPath CarFrom(const QString &kind) {
    QPainterPath path;
    if (kind == QStringLiteral("pitch")) {
        path.moveTo(7, 24);
        path.lineTo(33, 24);
        path.lineTo(33, 21);
        path.lineTo(28, 16);
        path.lineTo(16, 16);
        path.lineTo(12, 20);
        path.lineTo(7, 20);
        path.closeSubpath();
        path.addEllipse(QPointF(12, 26), 2.2, 2.2);
        path.addEllipse(QPointF(28, 26), 2.2, 2.2);
    } else if (kind == QStringLiteral("roll")) {
        path.moveTo(11, 25);
        path.lineTo(29, 25);
        path.lineTo(29, 20);
        path.lineTo(26, 15);
        path.lineTo(14, 15);
        path.lineTo(11, 20);
        path.closeSubpath();
        path.addRect(10, 25, 3, 3);
        path.addRect(27, 25, 3, 3);
    } else {
        path.moveTo(15, 30);
        path.lineTo(15, 12);
        path.quadTo(15, 8, 20, 6);
        path.quadTo(25, 8, 25, 12);
        path.lineTo(25, 30);
        path.closeSubpath();
        path.addRect(12, 12, 3, 4);
        path.addRect(25, 12, 3, 4);
        path.addRect(12, 25, 3, 4);
        path.addRect(25, 25, 3, 4);
    }
    return path;
}

// Which way a positive angle turns the car on the dial, as it turns in the
// world seen from that side: yaw (from above) and pitch (from the side)
// turn against the screen's clockwise, roll with it.
qreal Turn(const QString &kind) {
    return kind == QStringLiteral("roll") ? 1.0 : -1.0;
}

}  // namespace

AngleDialItem::AngleDialItem(QQuickItem *parent) : QQuickPaintedItem(parent) {
    setAcceptedMouseButtons(Qt::LeftButton);
    setAntialiasing(true);
}

void AngleDialItem::setKind(const QString &value) {
    if (kind_ == value) return;
    kind_ = value;
    update();
    emit kindChanged();
}

void AngleDialItem::setValue(qreal value) {
    if (qFuzzyCompare(value_ + 1000.0, value + 1000.0)) return;
    value_ = value;
    update();
    emit valueChanged();
}

void AngleDialItem::setColor(const QColor &value) {
    if (color_ == value) return;
    color_ = value;
    update();
    emit colorChanged();
}

qreal AngleDialItem::Normalized(qreal degrees) {
    qreal angle = std::fmod(degrees, 360.0);
    if (angle <= -180.0) angle += 360.0;
    if (angle > 180.0) angle -= 360.0;
    return std::round(angle * 10.0) / 10.0;
}

void AngleDialItem::paint(QPainter *painter) {
    const qreal size = std::min(width(), height());
    painter->setRenderHint(QPainter::Antialiasing);
    painter->translate((width() - size) * 0.5, (height() - size) * 0.5);
    painter->scale(size / 40.0, size / 40.0);
    // the face and its quarter marks
    painter->setPen(QPen(QColor(255, 255, 255, 36), 1.0));
    painter->setBrush(QColor(0, 0, 0, 64));
    painter->drawEllipse(QPointF(20, 20), 18.5, 18.5);
    painter->setPen(QPen(QColor(255, 255, 255, 90), 1.2));
    for (int quarter = 0; quarter < 4; ++quarter) {
        painter->save();
        painter->translate(20, 20);
        painter->rotate(quarter * 90.0);
        painter->drawLine(QPointF(0, -17.5), QPointF(0, -15));
        painter->restore();
    }
    // the car, turned
    painter->save();
    painter->translate(20, 20);
    painter->rotate(Turn(kind_) * value_);
    painter->translate(-20, -20);
    QColor fill = color_;
    fill.setAlpha(isEnabled() ? 64 : 28);
    QColor line = color_;
    if (!isEnabled()) line.setAlpha(110);
    painter->setPen(QPen(line, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->setBrush(fill);
    painter->drawPath(CarFrom(kind_));
    painter->restore();
}

qreal AngleDialItem::pointerAngle(const QPointF &point) const {
    return std::atan2(point.x() - width() * 0.5, -(point.y() - height() * 0.5)) * 180.0 / M_PI;
}

void AngleDialItem::mousePressEvent(QMouseEvent *event) {
    if (!isEnabled()) {
        event->ignore();
        return;
    }
    dragging_ = true;
    setKeepMouseGrab(true);
    startPointer_ = pointerAngle(event->position());
    startValue_ = value_;
    event->accept();
}

void AngleDialItem::mouseMoveEvent(QMouseEvent *event) {
    if (!dragging_) return;
    // (the car follows the pointer)
    qreal angle = startValue_ + Turn(kind_) * (pointerAngle(event->position()) - startPointer_);
    if (event->modifiers() & Qt::ShiftModifier) angle = std::round(angle / 15.0) * 15.0;
    const qreal normalized = Normalized(angle);
    if (!qFuzzyCompare(normalized + 1000.0, value_ + 1000.0)) emit edited(normalized);
    event->accept();
}

void AngleDialItem::mouseReleaseEvent(QMouseEvent *event) {
    dragging_ = false;
    setKeepMouseGrab(false);
    event->accept();
}

void AngleDialItem::wheelEvent(QWheelEvent *event) {
    if (!isEnabled() || event->angleDelta().y() == 0) {
        event->ignore();
        return;
    }
    const qreal step = (event->modifiers() & Qt::ShiftModifier) ? 0.1 : 1.0;
    emit edited(Normalized(value_ + (event->angleDelta().y() > 0 ? step : -step)));
    event->accept();
}

}  // namespace forevertas::viewer
