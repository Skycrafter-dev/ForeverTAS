#ifndef FOREVERTAS_VIEWER_WINDOW_TRACK_ITEM_H
#define FOREVERTAS_VIEWER_WINDOW_TRACK_ITEM_H

#include "viewer/race_viewer_controller.h"

#include <QColor>
#include <QPointer>
#include <QQuickPaintedItem>

#include <vector>

class QHoverEvent;
class QKeyEvent;
class QMouseEvent;
class QPainter;

namespace forevertas::viewer {

// A time window on a bar (QML WindowTrack), over the run's inputs, its
// checkpoints and the time shown. Two of them make a window's bars:
//  - the whole run (`zoomed` false) only moves the window: a click puts it
//    there, a drag carries it, its length kept, so a long run's bar can't
//    resize it by accident;
//  - the zoomed one shows the window with some room each side (kept still
//    while dragging), with its times under it, and sets its ends; after an
//    end is grabbed, the arrow keys move it a tick (Shift: ten).
// Edits come out as edited(fromMs, toMs), on whole ticks.
class WindowTrackItem : public QQuickPaintedItem {
    Q_OBJECT

    Q_PROPERTY(RaceViewerController *viewer READ viewer WRITE setViewer NOTIFY viewerChanged)
    Q_PROPERTY(qint64 fromMs READ fromMs WRITE setFromMs NOTIFY windowChanged)
    Q_PROPERTY(qint64 toMs READ toMs WRITE setToMs NOTIFY windowChanged)
    // The window ends where the search ends: drawn to the run's end, only its
    // start set here.
    Q_PROPERTY(bool toEnd READ toEnd WRITE setToEnd NOTIFY windowChanged)
    Q_PROPERTY(QColor color READ color WRITE setColor NOTIFY colorChanged)
    Q_PROPERTY(bool zoomed READ zoomed WRITE setZoomed NOTIFY zoomedChanged)
    // The search's end instead of a window: the run, the part searched up to
    // a gold mark dragged anywhere (toMs), and the preview's part after it
    // (to previewMs), hatched.
    Q_PROPERTY(bool endOnly READ endOnly WRITE setEndOnly NOTIFY zoomedChanged)
    Q_PROPERTY(qint64 previewMs READ previewMs WRITE setPreviewMs NOTIFY windowChanged)

public:
    explicit WindowTrackItem(QQuickItem *parent = nullptr);

    RaceViewerController *viewer() const { return viewer_; }
    void setViewer(RaceViewerController *viewer);
    qint64 fromMs() const { return fromMs_; }
    void setFromMs(qint64 value);
    qint64 toMs() const { return toMs_; }
    void setToMs(qint64 value);
    bool toEnd() const { return toEnd_; }
    void setToEnd(bool value);
    QColor color() const { return color_; }
    void setColor(const QColor &value);
    bool zoomed() const { return zoomed_; }
    void setZoomed(bool value);
    bool endOnly() const { return endOnly_; }
    void setEndOnly(bool value);
    qint64 previewMs() const { return previewMs_; }
    void setPreviewMs(qint64 value);

    void paint(QPainter *painter) override;

    // The stretch a zoomed bar shows for a window: the window and 30 % of
    // its length (at least half a second) each side, within [0, spanMs].
    struct Range {
        qint64 fromMs = 0;
        qint64 toMs = 0;
    };
    static Range ZoomedRange(qint64 fromMs, qint64 toMs, bool toEnd, qint64 spanMs, qint64 tickMs);
    // The whole run's bar moving a window of `fromMs`..`toMs` (pressed at
    // `pressMs`, now at `atMs`): its new start, the length kept. A press
    // outside the window centres it on the press first (`centred`).
    static qint64 MovedStart(qint64 fromMs, qint64 toMs, qint64 pressMs, qint64 atMs, bool centred,
                             qint64 spanMs, qint64 tickMs);

signals:
    void viewerChanged();
    void windowChanged();
    void colorChanged();
    void zoomedChanged();
    void edited(qint64 fromMs, qint64 toMs);

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseUngrabEvent() override;
    void hoverMoveEvent(QHoverEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    enum class Grab { None, From, To, Window };
    struct Column {
        float left = 0.0f;
        float right = 0.0f;
        bool brake = false;
    };
    qint64 tickMs() const;
    // The whole run (or the window's end when past it).
    qint64 spanMs() const;
    Range shownRange() const;
    qreal trackHeight() const;
    qreal xOf(const Range &range, qint64 ms) const;
    qint64 msAt(const Range &range, qreal x, bool withinBar = true) const;
    Grab grabAt(qreal x) const;
    void apply(qint64 fromMs, qint64 toMs);
    void rebuildColumns(const Range &range);

    QPointer<RaceViewerController> viewer_;
    qint64 fromMs_ = 0;
    qint64 toMs_ = 0;
    bool toEnd_ = false;
    QColor color_ = QColor(QStringLiteral("#7fe0b3"));
    bool zoomed_ = false;
    bool endOnly_ = false;
    qint64 previewMs_ = 0;
    // a drag: what was grabbed, the window and the bar's range when pressed
    Grab grab_ = Grab::None;
    Grab lastEnd_ = Grab::None;
    qint64 pressMs_ = 0;
    qint64 pressFromMs_ = 0;
    qint64 pressToMs_ = 0;
    bool centred_ = false;
    bool frozen_ = false;
    Range frozenRange_;
    // the inputs under the bar, kept for this range and width
    std::vector<Column> columns_;
    Range columnsRange_;
    int columnsWidth_ = -1;
    bool columnsStale_ = true;
    int nowPixel_ = -2;
};

}  // namespace forevertas::viewer

#endif
