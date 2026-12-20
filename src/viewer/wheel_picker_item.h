#ifndef FOREVERTAS_VIEWER_WHEEL_PICKER_ITEM_H
#define FOREVERTAS_VIEWER_WHEEL_PICKER_ITEM_H

#include <QColor>
#include <QQuickPaintedItem>

class QHoverEvent;
class QMouseEvent;
class QPainter;

namespace forevertas::viewer {

// A car seen from above, nose up (its body pointed at the front), with its
// four wheels to click: 0 front left, 1 front right, 2 back left, 3 back
// right. The chosen one is lit; clicked(wheel) says which was clicked.
class WheelPickerItem : public QQuickPaintedItem {
    Q_OBJECT
    // the wheel lit, or -1
    Q_PROPERTY(int wheel READ wheel WRITE setWheel NOTIFY wheelChanged)
    // the wheel under the pointer, or -1
    Q_PROPERTY(int hoveredWheel READ hoveredWheel NOTIFY hoveredWheelChanged)
    Q_PROPERTY(QColor color READ color WRITE setColor NOTIFY colorChanged)

public:
    explicit WheelPickerItem(QQuickItem *parent = nullptr);

    int wheel() const { return wheel_; }
    void setWheel(int value);
    int hoveredWheel() const { return hovered_; }
    QColor color() const { return color_; }
    void setColor(const QColor &value);

    void paint(QPainter *painter) override;

signals:
    void wheelChanged();
    void hoveredWheelChanged();
    void colorChanged();
    void clicked(int wheel);

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void hoverMoveEvent(QHoverEvent *event) override;
    void hoverLeaveEvent(QHoverEvent *event) override;

private:
    int wheelAt(const QPointF &point) const;
    void setHovered(int value);

    int wheel_ = -1;
    int hovered_ = -1;
    int pressed_ = -1;
    QColor color_ = QColor(QStringLiteral("#45b778"));
};

}  // namespace forevertas::viewer

#endif
