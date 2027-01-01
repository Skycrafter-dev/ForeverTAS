import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0
import "settings" as Settings

// One of a car pose's angles: a dial with the car seen from the side it
// turns about, dragged round (Shift: 15° steps) or nudged with the wheel,
// its degrees under it (dragged sideways or typed) and its name.
ColumnLayout {
    id: root

    // "yaw", "pitch" or "roll"
    property string kind: "yaw"
    property string value: "0"
    property bool running: false
    signal edited(string degrees)

    // narrower when the row is
    Layout.fillWidth: true
    Layout.preferredWidth: 70
    Layout.minimumWidth: 58
    Layout.maximumWidth: 76
    spacing: 1

    AngleDialItem {
        objectName: "angleDial_" + root.kind
        Layout.preferredWidth: 52
        Layout.preferredHeight: 52
        Layout.alignment: Qt.AlignHCenter
        kind: root.kind
        value: Number(root.value) || 0
        color: AppTheme.accent
        enabled: !root.running
        onEdited: degrees => root.edited(String(degrees))

        HoverHandler { id: dialHover }
        ToolTip.visible: dialHover.hovered
        ToolTip.delay: 600
        ToolTip.text: root.kind === "yaw" ? qsTr("Yaw: the car from above. Drag round (Shift: 15° steps), or scroll.")
                    : root.kind === "pitch" ? qsTr("Pitch: the car from the side. Drag round (Shift: 15° steps), or scroll.")
                                            : qsTr("Roll: the car from the front. Drag round (Shift: 15° steps), or scroll.")
    }
    Settings.ScrubNumberField {
        objectName: "angleField_" + root.kind
        Layout.fillWidth: true
        Layout.alignment: Qt.AlignHCenter
        leftPadding: 6
        scrubLabel: ""
        horizontalAlignment: TextInput.AlignHCenter
        value: root.value
        enabled: !root.running
        integer: false
        decimals: 1
        dragStep: 1
        wrapScrub: root.kind === "yaw"
        minimum: -180
        maximum: 180
        font.pixelSize: 12
        onEdited: value => root.edited(value)
    }
    Label {
        Layout.alignment: Qt.AlignHCenter
        text: root.kind === "yaw" ? qsTr("yaw") : root.kind === "pitch" ? qsTr("pitch") : qsTr("roll")
        color: AppTheme.textFaint
        font.pixelSize: 10
    }
}
