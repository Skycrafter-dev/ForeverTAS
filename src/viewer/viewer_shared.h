#ifndef FOREVERTAS_VIEWER_VIEWER_SHARED_H
#define FOREVERTAS_VIEWER_VIEWER_SHARED_H

#include "viewer/gamepad_input.h"
#include "viewer/whiteboard_model.h"

#include <QObject>
#include <QString>
#include <QVariantMap>

namespace forevertas::viewer {

// What every tab's race viewer shares (docs/TABS.md): the whiteboards (kept
// by map; the active tab's map is the one drawn on), the gamepad (it drives
// the active tab's race), the Graphics styles and the scripted telemetry.
class ViewerShared final : public QObject {
    Q_OBJECT

public:
    static ViewerShared &Instance();

    WhiteboardModel &whiteboard() { return whiteboard_; }
    GamepadInput &gamepad() { return gamepad_; }

    QVariantMap visualStyles() const { return visualStyles_; }
    void setVisualStyles(const QVariantMap &styles);
    QString telemetryScript() const { return telemetryScript_; }
    void setTelemetryScript(const QString &value);
    // The styles and the telemetry script as saved (a new viewer reads them
    // again): fallback when no script is saved or the saved one is legacy
    // (an older default).
    void load(const QString &fallback, const QString &legacy);

signals:
    // id: the style changed (empty: all of them); property: which one.
    void visualStylesChanged(const QString &id, const QString &property);
    void telemetryScriptChanged();

private:
    ViewerShared();
    WhiteboardModel whiteboard_;
    GamepadInput gamepad_;
    QVariantMap visualStyles_;
    QString telemetryScript_;

    friend class RaceViewerController;
    // One style's property (RaceViewerController normalizes it first).
    void setVisualStyle(const QString &id, const QString &property, const QVariantMap &style);
};

}  // namespace forevertas::viewer

#endif
