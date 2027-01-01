import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls

RowLayout {
    id: root
    readonly property alias voiceControl: control

    property string label
    // Its explanation in the Help panel (help/controls.json)
    property string helpId: ""
    property string value
    property bool running: false
    property string fieldObjectName: ""
    property real dragStep: 1
    property bool liveScrub: true
    property var valueParser: null
    property var expressionValueParser: null
    property var inputPattern: null
    property var valueFormatter: null
    property int decimals: 0
    property bool integer: true
    property real minimum: -Number.MAX_VALUE
    property real maximum: Number.MAX_VALUE
    property bool captureVisible: false
    property bool captureEnabled: true
    property string captureValue: ""
    property string captureToolTip: qsTr("Set to now")
    readonly property bool scrubbable: true
    // something just before the field (a button that changes it)
    property alias leading: leadingRow.data
    signal edited(string value)

    Layout.fillWidth: true
    spacing: 8

    RowLayout {
        Layout.fillWidth: true
        spacing: 4

        Label {
            Layout.fillWidth: true
            text: root.label
            wrapMode: Text.WordWrap
        }
    }

    RowLayout {
        id: leadingRow
        visible: visibleChildren.length > 0
        spacing: 4
    }

    // narrower when the row is
    ScrubNumberField {
        id: control
        objectName: root.fieldObjectName
        Layout.fillWidth: true
        Layout.preferredWidth: 126
        Layout.minimumWidth: 84
        Layout.maximumWidth: 126
        value: root.value
        enabled: !root.running
        dragStep: root.dragStep
        liveScrub: root.liveScrub
        valueParser: root.valueParser
        expressionValueParser: root.expressionValueParser
        inputPattern: root.inputPattern
        valueFormatter: root.valueFormatter
        decimals: root.decimals
        integer: root.integer
        minimum: root.minimum
        maximum: root.maximum
        onEdited: value => root.edited(value)
    }

    ThemeControls.ThemedIconButton {
        visible: root.captureVisible
        objectName: root.fieldObjectName + "CaptureButton"
        Layout.preferredWidth: 30
        Layout.preferredHeight: 30
        enabled: !root.running && root.captureEnabled
        icon.source: "qrc:/icons/clock.svg"
        icon.width: 16
        icon.height: 16
        ToolTip.visible: hovered
        ToolTip.text: root.captureToolTip
        Accessible.name: root.captureToolTip
        onClicked: root.edited(root.captureValue)
    }
}
