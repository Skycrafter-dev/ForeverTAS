#ifndef FOREVERTAS_APP_DOCK_DEFAULTS_H
#define FOREVERTAS_APP_DOCK_DEFAULTS_H

#include <QObject>
#include <QString>
#include <QVariantList>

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

    // The window size the default layout is comfortable in, and a first
    // start's window. In a smaller window the whole interface is drawn
    // smaller, so that a layout made at this size still fits.
    static constexpr qreal kReferenceWidth = 1420;
    static constexpr qreal kReferenceHeight = 820;
    // With the race view hidden, the panels' columns are all there is.
    static constexpr qreal kReferenceWidthWithoutRaceView = 720;
    // Below this the text is too small to read.
    static constexpr qreal kSmallestZoom = 0.7;
    // How large to draw the interface in a window of width x height, for the
    // zoom chosen in the View menu (userZoom). Never larger than chosen.
    Q_INVOKABLE static qreal zoomFor(qreal userZoom, qreal width, qreal height, bool raceView);

    // A group's tabs of these widths across its header, wrapping onto more rows when they don't fit: the
    // first row beside the header's buttons (firstRoom wide), the others its whole width (room). Each tab's
    // {x, row, width} (a tab wider than a row is cut to it).
    Q_INVOKABLE static QVariantList tabPlaces(const QVariantList &widths, qreal firstRoom, qreal room, qreal spacing);

private:
    DockDefaults() = default;
};

}  // namespace forevertas::app

#endif
