#include "viewer/race_overview_item.h"

#include "time_format.h"

#include <QHoverEvent>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>
#include <limits>

namespace forevertas::viewer {

namespace {

// Held away from the strip: the ticks a pixel halve every this many pixels,
// down to the finest (a tick every kFinestPixels pixels).
constexpr qreal kHalvingDistance = 40.0;
constexpr qreal kFinestPixels = 4.0;
const QColor kCurrentTickColor(QStringLiteral("#f3c85b"));

}  // namespace

RaceOverviewItem::RaceOverviewItem(QQuickItem *parent) : QQuickPaintedItem(parent) {
    setAcceptedMouseButtons(Qt::LeftButton);
    setAcceptHoverEvents(true);
    setAntialiasing(false);
}

void RaceOverviewItem::setViewer(RaceViewerController *viewer) {
    if (viewer_ == viewer) return;
    if (viewer_ != nullptr) disconnect(viewer_, nullptr, this, nullptr);
    viewer_ = viewer;
    columnsStale_ = true;
    if (viewer_ != nullptr) {
        connect(viewer_, &RaceViewerController::timeChanged, this, [this] { update(); });
        const auto stale = [this] {
            columnsStale_ = true;
            update();
        };
        connect(viewer_, &RaceViewerController::timelineChanged, this, stale);
        connect(viewer_, &RaceViewerController::stateChanged, this, stale);
    }
    update();
    emit viewerChanged();
}

void RaceOverviewItem::setHorizontal(bool value) {
    if (horizontal_ == value) return;
    horizontal_ = value;
    columnsStale_ = true;
    update();
    emit horizontalChanged();
}

void RaceOverviewItem::setWindowTicks(qreal value) {
    if (qFuzzyCompare(windowTicks_, value)) return;
    windowTicks_ = value;
    update();
    emit windowTicksChanged();
}

void RaceOverviewItem::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) {
    QQuickPaintedItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size()) columnsStale_ = true;
}

RaceOverviewItem::Scale RaceOverviewItem::ScaleFor(qint64 ticks, qreal length) {
    Scale scale;
    const auto pixels = static_cast<qint64>(std::floor(length));
    if (ticks <= 0 || pixels <= 0) return scale;
    if (ticks > pixels) {
        scale.ticksPerPixel = (ticks + pixels - 1) / pixels;
    } else {
        scale.pixelsPerTick = pixels / ticks;
    }
    return scale;
}

qint64 RaceOverviewItem::TickAt(const Scale &scale, qreal along, qint64 ticks) {
    const auto pixel = static_cast<qint64>(std::floor(std::max<qreal>(0.0, along)));
    const qint64 tick = scale.ticksPerPixel > 1 ? pixel * scale.ticksPerPixel : pixel / scale.pixelsPerTick;
    return std::clamp<qint64>(tick, 0, std::max<qint64>(0, ticks - 1));
}

qreal RaceOverviewItem::along(const QPointF &point) const {
    return horizontal_ ? point.x() : point.y();
}

qreal RaceOverviewItem::length() const {
    return horizontal_ ? width() : height();
}

qreal RaceOverviewItem::acrossOutside(const QPointF &point) const {
    const qreal across = horizontal_ ? point.y() : point.x();
    const qreal size = horizontal_ ? height() : width();
    return across < 0.0 ? -across : across > size ? across - size : 0.0;
}

void RaceOverviewItem::rebuildColumns() {
    columnsStale_ = false;
    columns_.clear();
    if (viewer_ == nullptr || !viewer_->loaded()) return;
    const qint64 ticks = viewer_->tickCount();
    const Scale scale = ScaleFor(ticks, length());
    const qint64 units = scale.ticksPerPixel > 1 ? (ticks + scale.ticksPerPixel - 1) / scale.ticksPerPixel : ticks;
    columns_.resize(static_cast<std::size_t>(std::max<qint64>(0, units)));
    for (qint64 tick = 0; tick < ticks; ++tick) {
        Column &column = columns_[static_cast<std::size_t>(tick / scale.ticksPerPixel)];
        const RaceViewerInputSample sample = viewer_->inputSample(tick);
        const float steering = std::clamp(sample.steering, -1.0f, 1.0f);
        column.left = std::max(column.left, -steering);
        column.right = std::max(column.right, steering);
        column.accelerate |= sample.accelerate > 0.0f;
        column.brake |= sample.brake > 0.0f;
    }
}

void RaceOverviewItem::paint(QPainter *painter) {
    const QRectF area = boundingRect();
    painter->fillRect(area, QColor(0, 0, 0, 70));
    if (viewer_ == nullptr || !viewer_->loaded() || viewer_->tickCount() <= 0) return;
    if (columnsStale_) rebuildColumns();
    const qint64 ticks = viewer_->tickCount();
    const Scale scale = ScaleFor(ticks, length());
    const qreal unitPixels = static_cast<qreal>(scale.pixelsPerTick);
    const qreal tickPixels = scale.ticksPerPixel > 1 ? 1.0 / static_cast<qreal>(scale.ticksPerPixel) : unitPixels;
    // across: left steering | pedals | right steering (horizontal: right on top)
    const qreal across = horizontal_ ? area.height() : area.width();
    const qreal pedals = std::clamp<qreal>(across * 0.22, 4.0, 10.0);
    const qreal pedalsStart = (across - pedals) * 0.5;
    const qreal steeringRoom = std::max<qreal>(0.0, pedalsStart - 1.0);
    const auto rect = [&](qreal alongStart, qreal alongSize, qreal acrossStart, qreal acrossSize) {
        return horizontal_ ? QRectF(alongStart, across - acrossStart - acrossSize, alongSize, acrossSize)
                           : QRectF(acrossStart, alongStart, acrossSize, alongSize);
    };
    QVector<QRectF> steering, accelerate, brake;
    for (std::size_t unit = 0; unit < columns_.size(); ++unit) {
        const Column &column = columns_[unit];
        const qreal at = static_cast<qreal>(unit) * unitPixels;
        if (column.left > 0.0f) {
            const qreal size = column.left * steeringRoom;
            steering.push_back(rect(at, unitPixels, pedalsStart - size, size));
        }
        if (column.right > 0.0f) steering.push_back(rect(at, unitPixels, pedalsStart + pedals, column.right * steeringRoom));
        if (column.accelerate) accelerate.push_back(rect(at, unitPixels, pedalsStart, pedals));
        if (column.brake) brake.push_back(rect(at, unitPixels, pedalsStart + pedals * 0.25, pedals * 0.5));
    }
    painter->setPen(Qt::NoPen);
    painter->setBrush(QColor(QStringLiteral("#4f9ddd")));
    painter->drawRects(steering);
    painter->setBrush(QColor(QStringLiteral("#3dbd73")));
    painter->drawRects(accelerate);
    painter->setBrush(QColor(QStringLiteral("#df5555")));
    painter->drawRects(brake);

    // seconds: the finest of 1, 5, 10, 30, 60 s at least 6 px apart, every
    // tenth (or minute) longer
    const qreal secondPixels = 100.0 * tickPixels;
    qint64 step = 60;
    for (const qint64 candidate : {1, 5, 10, 30, 60}) {
        if (secondPixels * static_cast<qreal>(candidate) >= 6.0) {
            step = candidate;
            break;
        }
    }
    const qint64 seconds = ticks / 100;
    for (qint64 second = step; second <= seconds; second += step) {
        const qreal at = std::floor(static_cast<qreal>(second) * secondPixels) + 0.5;
        const bool major = second % (step == 1 ? 10 : 60) == 0;
        painter->setPen(QColor(255, 255, 255, major ? 110 : 45));
        const qreal mark = major ? across * 0.5 : across * 0.22;
        if (horizontal_) {
            painter->drawLine(QPointF(at, across), QPointF(at, across - mark));
        } else {
            painter->drawLine(QPointF(0.0, at), QPointF(mark, at));
        }
    }

    // the stretch the timeline shows, and the time shown
    const qreal current = static_cast<qreal>(viewer_->timeMs()) / static_cast<qreal>(viewer_->tickDurationMs());
    if (windowTicks_ > 0.0) {
        const qreal from = (current - windowTicks_ * 0.5) * tickPixels;
        painter->setPen(QColor(255, 255, 255, 90));
        painter->setBrush(QColor(255, 255, 255, 22));
        painter->drawRect(rect(from, windowTicks_ * tickPixels, 0.5, across - 1.0));
    }
    const qreal at = std::floor(current * tickPixels) + 0.5;
    painter->setPen(QPen(kCurrentTickColor, 2.0));
    if (horizontal_) {
        painter->drawLine(QPointF(at, 0.0), QPointF(at, across));
    } else {
        painter->drawLine(QPointF(0.0, at), QPointF(across, at));
    }
}

void RaceOverviewItem::seek(qint64 tick) {
    if (viewer_ == nullptr) return;
    const qint64 timeMs = std::min<qint64>(tick * viewer_->tickDurationMs(), viewer_->timelineSeekLimitMs());
    viewer_->setTimeMs(timeMs);
    setReadout(tick);
}

void RaceOverviewItem::setReadout(qint64 tick) {
    const qint64 tickMs = viewer_ != nullptr ? viewer_->tickDurationMs() : 10;
    readoutText_ = QString::fromStdString(FormatRaceTimeMilliseconds(static_cast<double>(tick * tickMs)));
    emit readoutChanged();
}

void RaceOverviewItem::mousePressEvent(QMouseEvent *event) {
    if (viewer_ == nullptr || !viewer_->loaded() || viewer_->tickCount() <= 0) {
        event->ignore();
        return;
    }
    viewer_->pause();
    held_ = true;
    heldAlong_ = along(event->position());
    const qint64 tick = TickAt(ScaleFor(viewer_->tickCount(), length()), heldAlong_, viewer_->tickCount());
    heldTick_ = static_cast<double>(tick);
    seek(tick);
    event->accept();
}

void RaceOverviewItem::mouseMoveEvent(QMouseEvent *event) {
    if (!held_ || viewer_ == nullptr) return;
    const qint64 ticks = viewer_->tickCount();
    const Scale scale = ScaleFor(ticks, length());
    const qreal now = along(event->position());
    const qreal away = acrossOutside(event->position());
    if (away <= 0.0) {
        // on the strip: the tick under the pointer
        heldTick_ = static_cast<double>(TickAt(scale, now, ticks));
    } else {
        // away from it: finer, from where the pointer was
        const qreal base = scale.ticksPerPixel > 1 ? static_cast<qreal>(scale.ticksPerPixel)
                                                   : 1.0 / static_cast<qreal>(scale.pixelsPerTick);
        const qreal rate = std::max(1.0 / kFinestPixels, base / std::pow(2.0, away / kHalvingDistance));
        heldTick_ = std::clamp(heldTick_ + (now - heldAlong_) * rate, 0.0, static_cast<double>(ticks - 1));
    }
    heldAlong_ = now;
    seek(std::llround(heldTick_));
    event->accept();
}

void RaceOverviewItem::mouseReleaseEvent(QMouseEvent *event) {
    held_ = false;
    emit readoutChanged();
    event->accept();
}

void RaceOverviewItem::hoverMoveEvent(QHoverEvent *event) {
    if (viewer_ == nullptr || !viewer_->loaded() || viewer_->tickCount() <= 0) return;
    hovering_ = true;
    hoverAlong_ = along(event->position());
    if (!held_) setReadout(TickAt(ScaleFor(viewer_->tickCount(), length()), hoverAlong_, viewer_->tickCount()));
}

void RaceOverviewItem::hoverLeaveEvent(QHoverEvent *) {
    hovering_ = false;
    emit readoutChanged();
}

}  // namespace forevertas::viewer
