#include "viewer/window_track_item.h"

#include "app/unit_display.h"

#include <QCursor>
#include <QHoverEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace forevertas::viewer {

namespace {

// How near (px) to an end a press grabs that end.
constexpr qreal kEndReach = 8.0;
// The zoomed bar's times take this much under its track.
constexpr qreal kScaleHeight = 14.0;
const QColor kCurrentTickColor(QStringLiteral("#f3c85b"));

qint64 Snap(qint64 ms, qint64 tickMs) {
    return tickMs > 0 ? (ms >= 0 ? (ms + tickMs / 2) / tickMs * tickMs : 0) : ms;
}

}  // namespace

WindowTrackItem::WindowTrackItem(QQuickItem *parent) : QQuickPaintedItem(parent) {
    setAcceptedMouseButtons(Qt::LeftButton);
    setAcceptHoverEvents(true);
    setAntialiasing(false);
}

void WindowTrackItem::setViewer(RaceViewerController *viewer) {
    if (viewer_ == viewer) return;
    if (viewer_ != nullptr) disconnect(viewer_, nullptr, this, nullptr);
    viewer_ = viewer;
    columnsStale_ = true;
    if (viewer_ != nullptr) {
        // the time shown: drawn again only when shown and its line moves a pixel
        connect(viewer_, &RaceViewerController::timeChanged, this, [this] {
            if (!isVisible() || width() <= 0.0) return;
            const Range range = shownRange();
            const qint64 now = viewer_->timeMs();
            const int pixel = now < range.fromMs || now > range.toMs ? -1
                                                                     : static_cast<int>(std::floor(xOf(range, now)));
            if (pixel == nowPixel_) return;
            nowPixel_ = pixel;
            update();
        });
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

void WindowTrackItem::setFromMs(qint64 value) {
    if (fromMs_ == value) return;
    fromMs_ = value;
    update();
    emit windowChanged();
}

void WindowTrackItem::setToMs(qint64 value) {
    if (toMs_ == value) return;
    toMs_ = value;
    update();
    emit windowChanged();
}

void WindowTrackItem::setToEnd(bool value) {
    if (toEnd_ == value) return;
    toEnd_ = value;
    update();
    emit windowChanged();
}

void WindowTrackItem::setColor(const QColor &value) {
    if (color_ == value) return;
    color_ = value;
    update();
    emit colorChanged();
}

void WindowTrackItem::setZoomed(bool value) {
    if (zoomed_ == value) return;
    zoomed_ = value;
    columnsStale_ = true;
    update();
    emit zoomedChanged();
}

void WindowTrackItem::setEndOnly(bool value) {
    if (endOnly_ == value) return;
    endOnly_ = value;
    columnsStale_ = true;
    update();
    emit zoomedChanged();
}

void WindowTrackItem::setPreviewMs(qint64 value) {
    if (previewMs_ == value) return;
    previewMs_ = value;
    update();
    emit windowChanged();
}

qint64 WindowTrackItem::tickMs() const {
    return viewer_ != nullptr ? std::max(1, viewer_->tickDurationMs()) : 10;
}

qint64 WindowTrackItem::spanMs() const {
    const qint64 run = viewer_ != nullptr && viewer_->loaded() ? viewer_->durationMs() : 0;
    return std::max({run, toEnd_ ? fromMs_ + tickMs() : toMs_, tickMs()});
}

WindowTrackItem::Range WindowTrackItem::ZoomedRange(qint64 fromMs, qint64 toMs, bool toEnd, qint64 spanMs,
                                                    qint64 tickMs) {
    const qint64 end = toEnd ? spanMs : toMs;
    const qint64 pad = Snap(std::max<qint64>(500, (end - fromMs) * 3 / 10), tickMs);
    Range range{std::max<qint64>(0, fromMs - pad), std::min(spanMs, end + pad)};
    if (range.toMs - range.fromMs < 10 * tickMs) range.toMs = range.fromMs + 10 * tickMs;
    return range;
}

qint64 WindowTrackItem::MovedStart(qint64 fromMs, qint64 toMs, qint64 pressMs, qint64 atMs, bool centred,
                                   qint64 spanMs, qint64 tickMs) {
    const qint64 length = std::max<qint64>(0, toMs - fromMs);
    const qint64 start = centred ? pressMs - length / 2 : fromMs;
    return std::clamp<qint64>(Snap(start + (atMs - pressMs), tickMs), 0, std::max<qint64>(0, spanMs - length));
}

WindowTrackItem::Range WindowTrackItem::shownRange() const {
    // the search's end: the run and a little room past the end and the preview
    if (endOnly_) return {0, std::max({spanMs(), toMs_, previewMs_}) * 21 / 20};
    if (!zoomed_) return {0, spanMs()};
    if (frozen_) return frozenRange_;
    return ZoomedRange(fromMs_, toMs_, toEnd_, spanMs(), tickMs());
}

qreal WindowTrackItem::trackHeight() const {
    return zoomed_ ? std::max<qreal>(4.0, height() - kScaleHeight) : height();
}

qreal WindowTrackItem::xOf(const Range &range, qint64 ms) const {
    const qint64 span = std::max<qint64>(1, range.toMs - range.fromMs);
    return static_cast<qreal>(ms - range.fromMs) / static_cast<qreal>(span) * width();
}

qint64 WindowTrackItem::msAt(const Range &range, qreal x, bool withinBar) const {
    // (a drag goes on past the bar's ends, at the bar's scale)
    const qreal along = withinBar ? std::clamp<qreal>(x / std::max<qreal>(1.0, width()), 0.0, 1.0)
                                  : x / std::max<qreal>(1.0, width());
    return Snap(range.fromMs + static_cast<qint64>(std::llround(along * static_cast<qreal>(range.toMs - range.fromMs))),
                tickMs());
}

WindowTrackItem::Grab WindowTrackItem::grabAt(qreal x) const {
    if (endOnly_) return Grab::To;
    const Range range = shownRange();
    if (!zoomed_) return Grab::Window;
    const qreal from = xOf(range, fromMs_);
    const qreal to = xOf(range, toMs_);
    if (!toEnd_ && std::abs(x - to) <= kEndReach && std::abs(x - to) <= std::abs(x - from)) return Grab::To;
    if (std::abs(x - from) <= kEndReach) return Grab::From;
    if (x < from) return Grab::From;
    if (!toEnd_ && x > to) return Grab::To;
    return Grab::Window;
}

void WindowTrackItem::apply(qint64 fromMs, qint64 toMs) {
    if (fromMs == fromMs_ && toMs == toMs_) return;
    emit edited(fromMs, toMs);
}

void WindowTrackItem::rebuildColumns(const Range &range) {
    columnsStale_ = false;
    columnsRange_ = range;
    columnsWidth_ = static_cast<int>(std::floor(width()));
    columns_.assign(static_cast<std::size_t>(std::max(0, columnsWidth_)), Column{});
    if (viewer_ == nullptr || !viewer_->loaded() || columnsWidth_ <= 0) return;
    const qint64 ticks = viewer_->tickCount();
    const qint64 step = tickMs();
    for (int x = 0; x < columnsWidth_; ++x) {
        const qint64 first = msAt(range, x) / step;
        const qint64 last = std::max(first + 1, msAt(range, x + 1) / step);
        Column &column = columns_[static_cast<std::size_t>(x)];
        for (qint64 tick = std::max<qint64>(0, first); tick < std::min(ticks, last); ++tick) {
            const RaceViewerInputSample sample = viewer_->inputSample(tick);
            const float steering = std::clamp(sample.steering, -1.0f, 1.0f);
            column.left = std::max(column.left, -steering);
            column.right = std::max(column.right, steering);
            column.brake |= sample.brake > 0.0f;
        }
    }
}

void WindowTrackItem::paint(QPainter *painter) {
    const Range range = shownRange();
    const qreal track = trackHeight();
    painter->fillRect(QRectF(0.0, 0.0, width(), track), QColor(16, 22, 19));
    if (columnsStale_ || columnsRange_.fromMs != range.fromMs || columnsRange_.toMs != range.toMs ||
        columnsWidth_ != static_cast<int>(std::floor(width()))) {
        rebuildColumns(range);
    }

    // the inputs: steering up (right) and down (left) from the middle, brakes
    QVector<QRectF> steering, brake;
    const qreal middle = track * 0.5;
    const qreal reach = track * 0.45;
    for (std::size_t x = 0; x < columns_.size(); ++x) {
        const Column &column = columns_[x];
        const qreal at = static_cast<qreal>(x);
        if (column.right > 0.0f) steering.push_back(QRectF(at, middle - column.right * reach, 1.0, column.right * reach));
        if (column.left > 0.0f) steering.push_back(QRectF(at, middle, 1.0, column.left * reach));
        if (column.brake) brake.push_back(QRectF(at, middle - 2.0, 1.0, 4.0));
    }
    painter->setPen(Qt::NoPen);
    painter->setBrush(QColor(79, 157, 221, 140));
    painter->drawRects(steering);
    painter->setBrush(QColor(223, 85, 85, 160));
    painter->drawRects(brake);

    // checkpoints and the finish
    if (viewer_ != nullptr && viewer_->loaded()) {
        painter->setPen(QColor(255, 255, 255, 90));
        for (const std::int64_t at : viewer_->checkpointTimesMs()) {
            if (at < range.fromMs || at > range.toMs) continue;
            const qreal x = std::floor(xOf(range, at)) + 0.5;
            painter->drawLine(QPointF(x, 0.0), QPointF(x, track));
        }
    }

    if (endOnly_) {
        // like a window: searched from the start to its end (the handle), the
        // preview's part after it fainter
        const qreal mark = std::clamp<qreal>(xOf(range, toMs_), 0.0, width());
        painter->setPen(Qt::NoPen);
        QColor searched = color_;
        searched.setAlpha(62);
        painter->setBrush(searched);
        painter->drawRect(QRectF(0.0, 0.0, mark, track));
        if (previewMs_ > toMs_) {
            const qreal previewEnd = std::clamp<qreal>(xOf(range, previewMs_), 0.0, width());
            QColor preview = color_;
            preview.setAlpha(22);
            painter->setBrush(preview);
            painter->drawRect(QRectF(mark, 0.0, previewEnd - mark, track));
        }
        painter->setBrush(color_);
        painter->drawRect(QRectF(std::max(0.0, mark - 3.0), 0.0, 3.0, track));
        // the time shown
        if (viewer_ != nullptr && viewer_->loaded()) {
            const qint64 now = viewer_->timeMs();
            if (now >= range.fromMs && now <= range.toMs) {
                const qreal x = std::floor(xOf(range, now)) + 0.5;
                painter->setPen(QPen(kCurrentTickColor, 2.0));
                painter->drawLine(QPointF(x, 0.0), QPointF(x, track));
            }
        }
        return;
    }

    // the window
    const qint64 end = toEnd_ ? range.toMs : toMs_;
    const qreal left = std::clamp<qreal>(xOf(range, fromMs_), 0.0, width());
    const qreal right = std::clamp<qreal>(xOf(range, end), 0.0, width());
    QColor fill = color_;
    fill.setAlpha(62);
    painter->setPen(Qt::NoPen);
    painter->setBrush(fill);
    painter->drawRect(QRectF(left, 0.0, std::max<qreal>(1.0, right - left), track));
    const qreal edge = zoomed_ ? 3.0 : 1.0;
    painter->setBrush(color_);
    if (fromMs_ >= range.fromMs) painter->drawRect(QRectF(left, 0.0, edge, track));
    if (!toEnd_ && toMs_ <= range.toMs) painter->drawRect(QRectF(std::max(left, right - edge), 0.0, edge, track));

    // the time shown
    if (viewer_ != nullptr && viewer_->loaded()) {
        const qint64 now = viewer_->timeMs();
        if (now >= range.fromMs && now <= range.toMs) {
            const qreal x = std::floor(xOf(range, now)) + 0.5;
            painter->setPen(QPen(kCurrentTickColor, 2.0));
            painter->drawLine(QPointF(x, 0.0), QPointF(x, track));
        }
    }

    // the zoomed bar's times: the coarsest step showing at most six
    if (!zoomed_) return;
    const qint64 span = range.toMs - range.fromMs;
    qint64 step = 60000;
    for (const qint64 candidate : {100, 500, 1000, 2000, 5000, 10000, 30000, 60000}) {
        if (span / candidate <= 5) {
            step = candidate;
            break;
        }
    }
    QFont font = painter->font();
    font.setPixelSize(10);
    painter->setFont(font);
    painter->setPen(QColor(255, 255, 255, 120));
    const auto &display = app::DurationDisplay::Instance();
    for (qint64 at = (range.fromMs + step - 1) / step * step; at <= range.toMs; at += step) {
        const qreal x = xOf(range, at);
        const QString text = display.text(static_cast<double>(at));
        const qreal textWidth = painter->fontMetrics().horizontalAdvance(text);
        const qreal start = std::clamp<qreal>(x - textWidth * 0.5, 0.0, width() - textWidth);
        painter->drawLine(QPointF(std::floor(x) + 0.5, track), QPointF(std::floor(x) + 0.5, track + 3.0));
        painter->drawText(QRectF(start, track + 2.0, textWidth + 1.0, kScaleHeight - 2.0),
                          Qt::AlignLeft | Qt::AlignVCenter, text);
    }
}

void WindowTrackItem::mousePressEvent(QMouseEvent *event) {
    if (!isEnabled() || event->position().y() > trackHeight()) {
        event->ignore();
        return;
    }
    if (zoomed_) forceActiveFocus(Qt::MouseFocusReason);
    // the drag stays here wherever the pointer goes (over other panels, the
    // panel's scrolling)
    setKeepMouseGrab(true);
    const Range range = shownRange();
    frozenRange_ = range;
    frozen_ = zoomed_ || endOnly_;
    const qreal x = event->position().x();
    pressMs_ = msAt(range, x);
    pressFromMs_ = fromMs_;
    pressToMs_ = toEnd_ ? spanMs() : toMs_;
    grab_ = grabAt(x);
    centred_ = false;
    if (grab_ == Grab::Window && !zoomed_ && (pressMs_ < fromMs_ || pressMs_ > pressToMs_)) {
        // the whole run's bar: a press beside the window puts it there
        centred_ = true;
    }
    if (grab_ == Grab::From && std::abs(x - xOf(range, fromMs_)) > kEndReach) {
        pressFromMs_ = std::min(pressMs_, pressToMs_ - tickMs());
    }
    if (endOnly_) {
        pressFromMs_ = 0;
        pressToMs_ = std::max(pressMs_, tickMs());
    } else if (grab_ == Grab::To && std::abs(x - xOf(range, toMs_)) > kEndReach) {
        pressToMs_ = std::max(pressMs_, pressFromMs_ + tickMs());
    }
    if (grab_ == Grab::From || grab_ == Grab::To) lastEnd_ = grab_;
    mouseMoveEvent(event);
    event->accept();
}

void WindowTrackItem::mouseMoveEvent(QMouseEvent *event) {
    if (grab_ == Grab::None) return;
    const qint64 at = std::clamp<qint64>(msAt(frozen_ ? frozenRange_ : shownRange(), event->position().x(), false), 0,
                                         spanMs());
    const qint64 step = tickMs();
    const qint64 span = spanMs();
    switch (grab_) {
    case Grab::From: {
        const qint64 from = event->type() == QEvent::MouseButtonPress ? pressFromMs_ : at;
        apply(std::clamp<qint64>(from, 0, pressToMs_ - step), toEnd_ ? toMs_ : pressToMs_);
        break;
    }
    case Grab::To: {
        const qint64 to = event->type() == QEvent::MouseButtonPress ? pressToMs_ : at;
        if (endOnly_) {
            // (the end may go past the run: the bar's whole length)
            apply(0, std::clamp<qint64>(to, step, (frozen_ ? frozenRange_ : shownRange()).toMs));
            break;
        }
        apply(pressFromMs_, std::clamp<qint64>(to, pressFromMs_ + step, span));
        break;
    }
    case Grab::Window: {
        if (toEnd_) {
            // only the start moves when the window runs to the search's end
            const qint64 from = std::clamp<qint64>(
                    centred_ ? at : pressFromMs_ + (at - pressMs_), 0, std::max<qint64>(0, span - step));
            apply(from, toMs_);
            break;
        }
        const qint64 from = MovedStart(pressFromMs_, pressToMs_, pressMs_, at, centred_, span, step);
        apply(from, from + (pressToMs_ - pressFromMs_));
        break;
    }
    case Grab::None:
        break;
    }
    event->accept();
}

void WindowTrackItem::mouseReleaseEvent(QMouseEvent *event) {
    grab_ = Grab::None;
    setKeepMouseGrab(false);
    if (frozen_) {
        frozen_ = false;
        update();
    }
    event->accept();
}

void WindowTrackItem::mouseUngrabEvent() {
    // the grab taken away (a popup, the window losing it): the drag ends
    grab_ = Grab::None;
    setKeepMouseGrab(false);
    if (frozen_) {
        frozen_ = false;
        update();
    }
}

void WindowTrackItem::hoverMoveEvent(QHoverEvent *event) {
    switch (grabAt(event->position().x())) {
    case Grab::From:
    case Grab::To: {
        const Range range = shownRange();
        const qreal x = event->position().x();
        const bool onEnd = std::abs(x - xOf(range, fromMs_)) <= kEndReach ||
                           (!toEnd_ && std::abs(x - xOf(range, toMs_)) <= kEndReach);
        setCursor(QCursor(onEnd ? Qt::SizeHorCursor : Qt::PointingHandCursor));
        break;
    }
    default:
        setCursor(QCursor(Qt::OpenHandCursor));
        break;
    }
}

void WindowTrackItem::keyPressEvent(QKeyEvent *event) {
    const int by = event->key() == Qt::Key_Left ? -1 : event->key() == Qt::Key_Right ? 1 : 0;
    if (by == 0 || lastEnd_ == Grab::None || !isEnabled()) {
        event->ignore();
        return;
    }
    const qint64 step = tickMs() * ((event->modifiers() & Qt::ShiftModifier) ? 10 : 1) * by;
    if (lastEnd_ == Grab::From) {
        const qint64 end = toEnd_ ? spanMs() : toMs_;
        apply(std::clamp<qint64>(fromMs_ + step, 0, end - tickMs()), toMs_);
    } else if (!toEnd_) {
        apply(fromMs_, std::clamp<qint64>(toMs_ + step, fromMs_ + tickMs(), std::max(spanMs(), toMs_)));
    }
    event->accept();
}

}  // namespace forevertas::viewer
