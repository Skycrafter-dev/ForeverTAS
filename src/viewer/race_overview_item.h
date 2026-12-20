#ifndef FOREVERTAS_VIEWER_RACE_OVERVIEW_ITEM_H
#define FOREVERTAS_VIEWER_RACE_OVERVIEW_ITEM_H

#include "viewer/race_viewer_controller.h"

#include <QPointer>
#include <QQuickPaintedItem>

#include <vector>

class QHoverEvent;
class QMouseEvent;
class QPainter;

namespace forevertas::viewer {

// The whole run at a glance beside the timeline (QML RaceOverview): its
// inputs squeezed into the strip, the time shown and the stretch the timeline
// shows. Each pixel is a whole number of ticks (or ticks a whole number of
// pixels), so a click lands on an exact time: the time under the pointer,
// shown while hovering. Held and moved away from the strip, the pointer goes
// finer, halving the ticks per pixel every 40 px, down to single ticks.
class RaceOverviewItem : public QQuickPaintedItem {
    Q_OBJECT

    Q_PROPERTY(RaceViewerController *viewer READ viewer WRITE setViewer NOTIFY viewerChanged)
    // Time across instead of down, as the timeline beside it.
    Q_PROPERTY(bool horizontal READ horizontal WRITE setHorizontal NOTIFY horizontalChanged)
    // How many ticks the timeline beside it shows (its frame on the strip).
    Q_PROPERTY(qreal windowTicks READ windowTicks WRITE setWindowTicks NOTIFY windowTicksChanged)
    // The time the pointer points at (hovering, or held), for a label beside
    // the strip: shown, its text, and where along the strip.
    Q_PROPERTY(bool readoutShown READ readoutShown NOTIFY readoutChanged)
    Q_PROPERTY(QString readoutText READ readoutText NOTIFY readoutChanged)
    Q_PROPERTY(qreal readoutAlong READ readoutAlong NOTIFY readoutChanged)

public:
    explicit RaceOverviewItem(QQuickItem *parent = nullptr);

    RaceViewerController *viewer() const { return viewer_; }
    void setViewer(RaceViewerController *viewer);
    bool horizontal() const { return horizontal_; }
    void setHorizontal(bool value);
    qreal windowTicks() const { return windowTicks_; }
    void setWindowTicks(qreal value);
    bool readoutShown() const { return hovering_ || held_; }
    QString readoutText() const { return readoutText_; }
    qreal readoutAlong() const { return held_ ? heldAlong_ : hoverAlong_; }

    void paint(QPainter *painter) override;

    // The strip's scale for a run of `ticks` over `length` pixels: whole
    // ticks a pixel, or whole pixels a tick (one of them 1).
    struct Scale {
        qint64 ticksPerPixel = 1;
        qint64 pixelsPerTick = 1;
    };
    static Scale ScaleFor(qint64 ticks, qreal length);
    // The tick a click `along` the strip lands on.
    static qint64 TickAt(const Scale &scale, qreal along, qint64 ticks);

signals:
    void viewerChanged();
    void horizontalChanged();
    void windowTicksChanged();
    void readoutChanged();

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void hoverMoveEvent(QHoverEvent *event) override;
    void hoverLeaveEvent(QHoverEvent *event) override;
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;

private:
    // Each pixel along: its ticks' steering extent and whether the pedals
    // were down (the inputs, kept until they or the size change).
    struct Column {
        float left = 0.0f;
        float right = 0.0f;
        bool accelerate = false;
        bool brake = false;
    };
    qreal along(const QPointF &point) const;
    qreal acrossOutside(const QPointF &point) const;
    qreal length() const;
    void seek(qint64 tick);
    void setReadout(qint64 tick);
    void rebuildColumns();

    QPointer<RaceViewerController> viewer_;
    bool horizontal_ = false;
    qreal windowTicks_ = 0.0;
    std::vector<Column> columns_;
    bool columnsStale_ = true;
    // the pointer: hovering (its tick shown), or held (fine moves)
    bool hovering_ = false;
    qreal hoverAlong_ = 0.0;
    bool held_ = false;
    qreal heldAlong_ = 0.0;
    double heldTick_ = 0.0;
    QString readoutText_;
};

}  // namespace forevertas::viewer

#endif
