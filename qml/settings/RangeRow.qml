import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls

// A lowest and a highest value as one row: "Added per attempt  0 to 2".
RowLayout {
    id: root

    property string label
    // Its explanation in the Help panel (help/controls.json)
    property string helpId: ""
    property string lowValue
    property string highValue
    property bool running: false
    property string lowObjectName: ""
    property string highObjectName: ""
    property string unit: ""
    property real dragStep: 1
    property int decimals: 0
    property bool integer: true
    property real minimum: -Number.MAX_VALUE
    property real maximum: Number.MAX_VALUE
    property var valueParser: null
    property var valueFormatter: null
    signal lowEdited(string value)
    signal highEdited(string value)

    Layout.fillWidth: true
    spacing: 6

    Label {
        Layout.fillWidth: true
        text: root.label
        wrapMode: Text.WordWrap
    }
    ScrubNumberField {
        objectName: root.lowObjectName
        Layout.preferredWidth: 84
        value: root.lowValue
        enabled: !root.running
        dragStep: root.dragStep
        decimals: root.decimals
        integer: root.integer
        minimum: root.minimum
        maximum: root.maximum
        valueParser: root.valueParser
        valueFormatter: root.valueFormatter
        onEdited: value => root.lowEdited(value)
    }
    Label {
        text: qsTr("to")
        color: ThemeControls.AppTheme.textMuted
    }
    ScrubNumberField {
        objectName: root.highObjectName
        Layout.preferredWidth: 84
        value: root.highValue
        enabled: !root.running
        dragStep: root.dragStep
        decimals: root.decimals
        integer: root.integer
        minimum: root.minimum
        maximum: root.maximum
        valueParser: root.valueParser
        valueFormatter: root.valueFormatter
        onEdited: value => root.highEdited(value)
    }
    Label {
        visible: root.unit.length > 0
        text: root.unit
        color: ThemeControls.AppTheme.textMuted
    }
}
