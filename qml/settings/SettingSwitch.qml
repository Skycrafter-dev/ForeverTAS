import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls

RowLayout {
    id: root

    property string label
    // Its explanation in the Help panel (help/controls.json)
    property string helpId: ""
    property bool checked: false
    property bool running: false
    property alias voiceControl: nativeSwitch
    signal toggled(bool checked)

    Layout.fillWidth: true
    spacing: 12

    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        Label {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            text: root.label
            wrapMode: Text.WordWrap
        }
    }

    ThemeControls.ThemedSwitch {
        id: nativeSwitch
        checked: root.checked
        enabled: !root.running
        onToggled: root.toggled(checked)
    }
}
