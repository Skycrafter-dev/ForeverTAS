import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls

// One input (steering, accelerate or brake) of a pass that treats them
// alike: its name in the timeline's colour and a switch; its settings show
// only while it is on.
Rectangle {
    id: root

    property string title
    property color channelColor
    property bool checked: false
    property bool running: false
    property string helpId: ""
    property string switchObjectName: ""
    default property alias content: inner.data
    signal toggled(bool checked)

    Layout.fillWidth: true
    implicitHeight: column.implicitHeight + 16
    radius: 9
    color: ThemeControls.AppTheme.panelAlternate
    border.width: 1
    border.color: checked ? Qt.rgba(root.channelColor.r, root.channelColor.g, root.channelColor.b, 0.45)
                          : ThemeControls.AppTheme.border

    ColumnLayout {
        id: column
        anchors.fill: parent
        anchors.margins: 8
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 8
            Rectangle {
                Layout.preferredWidth: 10
                Layout.preferredHeight: 10
                radius: 3
                color: root.channelColor
                opacity: root.checked ? 1 : 0.4
            }
            Label {
                Layout.fillWidth: true
                text: root.title
                font.weight: Font.DemiBold
                color: root.checked ? ThemeControls.AppTheme.text : ThemeControls.AppTheme.textMuted
            }
            ThemeControls.ThemedSwitch {
                objectName: root.switchObjectName
                checked: root.checked
                enabled: !root.running
                Accessible.name: root.title
                onToggled: root.toggled(checked)
            }
        }
        ColumnLayout {
            id: inner
            Layout.fillWidth: true
            visible: root.checked
            spacing: 8
        }
    }
}
