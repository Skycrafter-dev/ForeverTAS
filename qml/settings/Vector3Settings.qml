import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls

// x, y and z on one row, each a field dragged sideways (its axis's colour),
// its name at the left.
RowLayout {
    id: root

    property string title
    property var settings: ({})
    property var updateSetting
    property bool running: false
    property string xKey: "x"
    property string yKey: "y"
    property string zKey: "z"
    property real dragStep: 0.1
    property int decimals: 3
    property real minimum: -Number.MAX_VALUE
    property real maximum: Number.MAX_VALUE

    Layout.fillWidth: true
    spacing: 4

    Label {
        visible: root.title.length > 0
        Layout.preferredWidth: 64
        text: root.title
        color: ThemeControls.AppTheme.textMuted
        elide: Text.ElideRight
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        ScrubNumberField {
            Layout.fillWidth: true
            axis: "x"
            value: root.settings[root.xKey] ?? ""
            enabled: !root.running
            integer: false
            dragStep: root.dragStep
            decimals: root.decimals
            minimum: root.minimum
            maximum: root.maximum
            onEdited: value => root.updateSetting(root.xKey, value)
        }
        ScrubNumberField {
            Layout.fillWidth: true
            axis: "y"
            value: root.settings[root.yKey] ?? ""
            enabled: !root.running
            integer: false
            dragStep: root.dragStep
            decimals: root.decimals
            minimum: root.minimum
            maximum: root.maximum
            onEdited: value => root.updateSetting(root.yKey, value)
        }
        ScrubNumberField {
            Layout.fillWidth: true
            axis: "z"
            value: root.settings[root.zKey] ?? ""
            enabled: !root.running
            integer: false
            dragStep: root.dragStep
            decimals: root.decimals
            minimum: root.minimum
            maximum: root.maximum
            onEdited: value => root.updateSetting(root.zKey, value)
        }
    }
}
