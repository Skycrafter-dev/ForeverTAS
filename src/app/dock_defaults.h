#ifndef FOREVERTAS_APP_DOCK_DEFAULTS_H
#define FOREVERTAS_APP_DOCK_DEFAULTS_H

#include <QObject>
#include <QString>

namespace forevertas::app {

// The window's panels as they first are, and after View > Reset layout
// (QML: DockDefaults): Inputs over Graphics on the left, Base to Code as tabs
// on the right over Help, then Results and History, the race viewer header above the
// race view, and the race view's overlays floating where they fit.
class DockDefaults : public QObject {
    Q_OBJECT

public:
    static DockDefaults &Instance();

    // For an area of width x height with these margin, gap and header
    // height: DockLayout's state (JSON).
    Q_INVOKABLE static QString state(qreal width, qreal height, qreal margin, qreal gap, qreal headerHeight);

private:
    DockDefaults() = default;
};

}  // namespace forevertas::app

#endif
