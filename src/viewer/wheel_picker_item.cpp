#include "viewer/wheel_picker_item.h"

#include <QHoverEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

#include <array>
#include <cmath>

namespace forevertas::viewer {

namespace {

// In a 40 x 56 box: each wheel's centre (front left, front right, back
// left, back right) and radius.
constexpr std::array<QPointF, 4> kWheels{{{9, 18}, {31, 18}, {9, 42}, {31, 42}}};
constexpr qreal kWheelRadius = 5.5;

}  // namespace

WheelPickerItem::WheelPickerItem(QQuickItem *parent) : QQuickPaintedItem(parent) {
    setAcceptedMouseButtons(Qt::LeftButton);
    setAcceptHoverEvents(true);
    setAntialiasing(true);
}

void WheelPickerItem::setWheel(int value) {
    if (wheel_ == value) return;
    wheel_ = value;
    update();
    emit wheelChanged();
}

void WheelPickerItem::setColor(const QColor &value) {
    if (color_ == value) return;
    color_ = value;
    update();
    emit colorChanged();
}

void WheelPickerItem::paint(QPainter *painter) {
    const qreal scale = std::min(width() / 40.0, height() / 56.0);
    painter->setRenderHint(QPainter::Antialiasing);
    painter->translate((width() - 40.0 * scale) * 0.5, (height() - 56.0 * scale) * 0.5);
    painter->scale(scale, scale);
    const qreal dim = isEnabled() ? 1.0 : 0.45;
    // the body: rounded at the back, drawn out to a point at the front
    QPainterPath body;
    body.moveTo(20, 2);
    body.cubicTo(27, 10, 29, 16, 29, 24);
    body.lineTo(29, 46);
    body.quadTo(29, 53, 20, 53);
    body.quadTo(11, 53, 11, 46);
    body.lineTo(11, 24);
    body.cubicTo(11, 16, 13, 10, 20, 2);
    QColor line(255, 255, 255, static_cast<int>(110 * dim));
    painter->setPen(QPen(line, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->setBrush(QColor(255, 255, 255, static_cast<int>(22 * dim)));
    painter->drawPath(body);
    for (int index = 0; index < 4; ++index) {
        const bool lit = index == wheel_;
        const bool over = index == hovered_ && isEnabled();
        QColor fill = lit ? color_ : QColor(255, 255, 255, over ? 70 : 30);
        if (!isEnabled()) fill.setAlphaF(fill.alphaF() * dim);
        QColor edge = lit ? color_ : QColor(255, 255, 255, over ? 200 : 130);
        if (!isEnabled()) edge.setAlphaF(edge.alphaF() * dim);
        painter->setPen(QPen(edge, lit || over ? 1.6 : 1.2));
        painter->setBrush(fill);
        painter->drawEllipse(kWheels[static_cast<std::size_t>(index)], kWheelRadius, kWheelRadius);
    }
}

int WheelPickerItem::wheelAt(const QPointF &point) const {
    const qreal scale = std::min(width() / 40.0, height() / 56.0);
    if (!(scale > 0.0)) return -1;
    const QPointF local((point.x() - (width() - 40.0 * scale) * 0.5) / scale,
                        (point.y() - (height() - 56.0 * scale) * 0.5) / scale);
    for (int index = 0; index < 4; ++index) {
        const QPointF d = local - kWheels[static_cast<std::size_t>(index)];
        // (a little more than the wheel: they are small)
        if (std::hypot(d.x(), d.y()) <= kWheelRadius + 3.0) return index;
    }
    return -1;
}

void WheelPickerItem::setHovered(int value) {
    if (hovered_ == value) return;
    hovered_ = value;
    update();
    emit hoveredWheelChanged();
}

void WheelPickerItem::mousePressEvent(QMouseEvent *event) {
    pressed_ = isEnabled() ? wheelAt(event->position()) : -1;
    if (pressed_ < 0) {
        event->ignore();
        return;
    }
    event->accept();
}

void WheelPickerItem::mouseReleaseEvent(QMouseEvent *event) {
    const int released = wheelAt(event->position());
    if (released >= 0 && released == pressed_) emit clicked(released);
    pressed_ = -1;
    event->accept();
}

void WheelPickerItem::hoverMoveEvent(QHoverEvent *event) {
    setHovered(wheelAt(event->position()));
}

void WheelPickerItem::hoverLeaveEvent(QHoverEvent *) {
    setHovered(-1);
}

}  // namespace forevertas::viewer
