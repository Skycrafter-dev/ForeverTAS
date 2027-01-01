#include "app/dock_defaults.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVariantMap>

#include <algorithm>

namespace forevertas::app {
namespace {

QJsonObject Tabs(const QString &id, const QStringList &panels) {
    return {{QStringLiteral("type"), QStringLiteral("tabs")},
            {QStringLiteral("id"), id},
            {QStringLiteral("tabs"), QJsonArray::fromStringList(panels)},
            {QStringLiteral("current"), panels.front()}};
}

QJsonObject Split(const QString &id, const QString &direction, qreal ratio, const QJsonObject &a, const QJsonObject &b,
                  qreal size = -1) {
    QJsonObject split{{QStringLiteral("type"), QStringLiteral("split")}, {QStringLiteral("id"), id},
                      {QStringLiteral("dir"), direction},              {QStringLiteral("ratio"), ratio},
                      {QStringLiteral("a"), a},                        {QStringLiteral("b"), b}};
    if (size >= 0) split.insert(QStringLiteral("size"), size);
    return split;
}

QJsonObject Floating(const QString &id, const QString &panel, qreal x, qreal y, qreal width, qreal height,
                     bool firstPlacement = false) {
    return {{QStringLiteral("id"), id},
            {QStringLiteral("tabs"), QJsonArray{panel}},
            {QStringLiteral("current"), panel},
            {QStringLiteral("rect"), QJsonObject{{QStringLiteral("x"), x},
                                                 {QStringLiteral("y"), y},
                                                 {QStringLiteral("w"), width},
                                                 {QStringLiteral("h"), height}}},
            {QStringLiteral("collapsed"), false},
            {QStringLiteral("firstPlacement"), firstPlacement}};
}

}  // namespace

DockDefaults &DockDefaults::Instance() {
    static DockDefaults *defaults = new DockDefaults();
    return *defaults;
}

qreal DockDefaults::zoomFor(qreal userZoom, qreal width, qreal height, bool raceView) {
    if (width <= 0 || height <= 0) return userZoom;
    const qreal fit = std::min(width / (raceView ? kReferenceWidth : kReferenceWidthWithoutRaceView),
                               height / kReferenceHeight);
    return fit >= 1 ? userZoom : std::max(std::min(userZoom, kSmallestZoom), userZoom * fit);
}

QVariantList DockDefaults::tabPlaces(const QVariantList &widths, qreal firstRoom, qreal room, qreal spacing) {
    QVariantList places;
    int row = 0;
    qreal x = 0;
    for (const QVariant &value : widths) {
        const qreal rowRoom = std::max<qreal>(0, row == 0 ? firstRoom : room);
        qreal width = std::min(value.toReal(), std::max<qreal>(0, room));
        // (a row's first tab stays on it, cut to it if need be)
        if (x > 0 && x + width > rowRoom) {
            ++row;
            x = 0;
        }
        if (x == 0) width = std::min(width, std::max<qreal>(0, row == 0 ? firstRoom : room));
        places.append(QVariantMap{{QStringLiteral("x"), x}, {QStringLiteral("row"), row}, {QStringLiteral("width"), width}});
        x += width + spacing;
    }
    return places;
}

QString DockDefaults::state(qreal w, qreal h, qreal m, qreal g, qreal hh) {
    const qreal left = 300, right = 390;
    const qreal headerHeight = hh + 52;
    const qreal x0 = m + left + g, x1 = m + w - right - g;
    const qreal y0 = m + headerHeight + g, y1 = m + h;
    const qreal middle = (x0 + x1) / 2;
    // The whiteboard toolbar gets taller while drawing (two rows of buttons
    // when narrow); leave it room.
    const qreal whiteboardWidth = std::min<qreal>(520, std::max<qreal>(330, (x1 - x0 - 24) * 0.6));
    const qreal whiteboardHeight = hh + 46;
    const qreal whiteboardRoom = hh + 164;
    const qreal telemetryHeight = hh + 46;
    const qreal playbackHeight = hh + 58;
    // Camera sits top right of the race view, next to the whiteboard when
    // there is room, under it otherwise; below 440 px its buttons wrap.
    const qreal room = x1 - x0 - 24 - whiteboardWidth - g;
    const qreal cameraWidth = std::max<qreal>(260, std::min<qreal>(480, room));
    const qreal cameraHeight = hh + (cameraWidth < 440 ? 80 : 44);
    const qreal cameraY = room >= 260 ? y0 + 12 : y0 + 12 + whiteboardRoom + g;
    // A small race view (a laptop's screen): floating panels would cover the car, which the chase cameras show
    // in its lower middle. Playback is a strip under it instead, and Scripted telemetry starts closed.
    const bool small = x1 - x0 < 650 || y1 - y0 < 520;
    const QJsonObject center{{QStringLiteral("type"), QStringLiteral("center")}, {QStringLiteral("id"), QStringLiteral("center")}};
    const QJsonObject view = small ? Split(QStringLiteral("g13"), QStringLiteral("column"), 0.85, center,
                                           Tabs(QStringLiteral("g14"), {QStringLiteral("playback")}),
                                           playbackHeight)
                                   : center;
    const qreal bottom = small ? y1 - playbackHeight - g : y1;
    const QJsonObject root = Split(
            QStringLiteral("g1"), QStringLiteral("row"), left / std::max<qreal>(1, w - g),
            Split(QStringLiteral("g2"), QStringLiteral("column"), 0.5,
                  Tabs(QStringLiteral("g3"), {QStringLiteral("inputs"), QStringLiteral("attempts")}),
                  Tabs(QStringLiteral("g4"), {QStringLiteral("graphics"), QStringLiteral("tases")})),
            Split(QStringLiteral("g5"), QStringLiteral("row"),
                  (w - left - right - 2 * g) / std::max<qreal>(1, w - left - 2 * g),
                  Split(QStringLiteral("g6"), QStringLiteral("column"), headerHeight / std::max<qreal>(1, h - g),
                        Tabs(QStringLiteral("g7"), {QStringLiteral("race")}), view, headerHeight),
                  // (TAS together, closed until a session, docked with them:
                  // never over the race view and the car)
                  // (Help under the settings it explains)
                  Split(QStringLiteral("g9"), QStringLiteral("column"), 0.68,
                        Split(QStringLiteral("g11"), QStringLiteral("column"), 0.8,
                              Tabs(QStringLiteral("g8"), {QStringLiteral("base"), QStringLiteral("target"),
                                                          QStringLiteral("conditions"), QStringLiteral("triggers"), QStringLiteral("passes"), QStringLiteral("search"),
                                                          QStringLiteral("code"), QStringLiteral("liveTas")}),
                              Tabs(QStringLiteral("g12"), {QStringLiteral("help")})),
                        Split(QStringLiteral("g15"), QStringLiteral("column"), 0.12,
                              Tabs(QStringLiteral("g16"), {QStringLiteral("searchControls")}),
                              Tabs(QStringLiteral("g10"), {QStringLiteral("results"), QStringLiteral("history")}))),
                  right),
            left);
    QJsonArray floating{
            Floating(QStringLiteral("g20"), QStringLiteral("whiteboard"), x0 + 12, y0 + 12, whiteboardWidth,
                     whiteboardHeight),
            Floating(QStringLiteral("g21"), QStringLiteral("drawings"), x0 + 12, y0 + 12 + whiteboardRoom + g, 330, 420),
            Floating(QStringLiteral("g22"), QStringLiteral("camera"), x1 - 12 - cameraWidth, cameraY, cameraWidth,
                     cameraHeight),
            Floating(QStringLiteral("g23"), QStringLiteral("telemetry"), x1 - 12 - 300, cameraY + cameraHeight + g, 300,
                     telemetryHeight, small),
            Floating(QStringLiteral("g24"), QStringLiteral("splits"), x1 - 12 - 230,
                     cameraY + cameraHeight + g + telemetryHeight + g, 230, hh + 230),
            Floating(QStringLiteral("g26"), QStringLiteral("manualDrive"), middle - 130,
                     bottom - 12 - (small ? 0 : playbackHeight + g) - (hh + 36), 260, hh + 36),
            // (closed: the race view's lower right, when asked for)
            Floating(QStringLiteral("g27"), QStringLiteral("speedometer"), x1 - 12 - 230, y1 - 12 - (hh + 84), 230,
                     hh + 84, true),
            Floating(QStringLiteral("g28"), QStringLiteral("gearRevs"), x1 - 12 - 270,
                     y1 - 12 - (hh + 84) - g - (hh + 64), 270, hh + 64, true)};
    if (!small) {
        floating.append(Floating(QStringLiteral("g25"), QStringLiteral("playback"), middle - 215,
                                 y1 - 12 - playbackHeight, 430, playbackHeight));
    }
    QJsonArray closed{QStringLiteral("liveTas"), QStringLiteral("speedometer"), QStringLiteral("gearRevs")};
    if (small) closed.append(QStringLiteral("telemetry"));
    // (the area it was made for: made again for another, or applied once the window's has changed, the
    // floating panels are moved from it as a resize would)
    return QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                                       {QStringLiteral("nextId"), 40},
                                                       {QStringLiteral("root"), root},
                                                       {QStringLiteral("floating"), floating},
                                                       {QStringLiteral("closed"), closed},
                                                       {QStringLiteral("area"), QJsonArray{m, m, w, h}}})
                                     .toJson(QJsonDocument::Compact));
}

}  // namespace forevertas::app
