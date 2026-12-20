#ifndef FOREVERTAS_VIEWER_ANGLE_DIAL_ITEM_H
#define FOREVERTAS_VIEWER_ANGLE_DIAL_ITEM_H

#include <QColor>
#include <QQuickPaintedItem>

class QMouseEvent;
class QPainter;
class QWheelEvent;

namespace forevertas::viewer {

// One of a car pose's angles as a dial (QML AngleDial) showing the car from
// the side it turns about: from above for the yaw, from the side for the
// pitch, from the front for the roll. Dragged round it follows the pointer
// (Shift: steps of 15°); the wheel nudges it a degree (Shift: a tenth).
// Changes come out as edited(degrees), within (-180, 180].
class AngleDialItem : public QQuickPaintedItem {
    Q_OBJECT
    // "yaw", "pitch" or "roll"
    Q_PROPERTY(QString kind READ kind WRITE setKind NOTIFY kindChanged)
    Q_PROPERTY(qreal value READ value WRITE setValue NOTIFY valueChanged)
    Q_PROPERTY(QColor color READ color WRITE setColor NOTIFY colorChanged)

public:
    explicit AngleDialItem(QQuickItem *parent = nullptr);

    QString kind() const { return kind_; }
    void setKind(const QString &value);
    qreal value() const { return value_; }
    void setValue(qreal value);
    QColor color() const { return color_; }
    void setColor(const QColor &value);

    void paint(QPainter *painter) override;

    // An angle in degrees brought within (-180, 180], to a tenth.
    static qreal Normalized(qreal degrees);

signals:
    void kindChanged();
    void valueChanged();
    void colorChanged();
    void edited(qreal degrees);

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    qreal pointerAngle(const QPointF &point) const;

    QString kind_ = QStringLiteral("yaw");
    qreal value_ = 0.0;
    QColor color_ = QColor(QStringLiteral("#45b778"));
    bool dragging_ = false;
    qreal startPointer_ = 0.0;
    qreal startValue_ = 0.0;
};

}  // namespace forevertas::viewer

#endif
