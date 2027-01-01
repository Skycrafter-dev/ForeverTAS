import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

// One end of a time window, typed in the time units chosen (whole ticks),
// compact for a window's header, with a small clock that sets it to the time
// shown. Text that isn't a time is kept as typed and explained by errorText.
Item {
    id: root
    objectName: fieldObjectName + "Editor"

    property string value: ""
    property string label: ""
    property bool running: false
    property string fieldObjectName: ""
    // the time shown (ms), "" for no clock
    property string nowValue: ""
    property bool nowEnabled: false
    readonly property var parsed: DurationDisplay.parse(value)
    readonly property string parsedMs: parsed.valid ? parsed.milliseconds : "0"
    readonly property string errorText: /^\d+$/.test(value) && parsed.valid
        ? "" : parsed.error || qsTr("Invalid millisecond value.")
    signal edited(string value)

    implicitWidth: field.implicitWidth
    implicitHeight: field.implicitHeight
    // narrower when the row is (without its drag arrow below 84 px)
    Layout.fillWidth: true
    Layout.preferredWidth: 92
    Layout.minimumWidth: 70
    Layout.maximumWidth: 92

    ScrubNumberField {
        id: field
        objectName: root.fieldObjectName
        anchors.fill: parent
        leftPadding: root.width < 84 ? 6 : 18
        scrubLabel: root.width < 84 ? "" : "↔"
        rightPadding: root.nowValue.length > 0 ? 20 : 8
        value: DurationDisplay.format(root.value, DurationDisplay.unit)
        enabled: !root.running
        dragStep: 10
        minimum: 0
        // Keep clock punctuation, comma/decimal fractions and optional ms/s units.
        inputPattern: /^[0-9:.,\s]+(?:m?s)?$/i
        valueParser: function(text) {
            const parsed = DurationDisplay.parse(text)
            return parsed.valid ? Number(parsed.milliseconds) : NaN
        }
        expressionValueParser: value => DurationDisplay.expressionMilliseconds(value)
        valueFormatter: function(value) {
            return DurationDisplay.format(String(Math.round(value / 10) * 10), DurationDisplay.unit)
        }
        Accessible.name: root.label
        ToolTip.visible: validationFailed || (hovered && root.label.length > 0)
        ToolTip.text: validationFailed ? validationHint : root.label
        onEdited: value => {
            const result = DurationDisplay.parse(value)
            root.edited(result.valid ? result.milliseconds : value)
        }
    }

    ThemeControls.ThemedIconButton {
        id: nowButton
        padding: 3

        objectName: root.fieldObjectName + "Now"
        visible: root.nowValue.length > 0
        anchors.right: parent.right
        anchors.rightMargin: 4
        anchors.verticalCenter: parent.verticalCenter
        width: 18
        height: 18
        enabled: root.nowEnabled && !root.running
        hoverEnabled: true
        focusPolicy: Qt.NoFocus
        Accessible.name: qsTr("Set to the time shown")
        ToolTip.visible: hovered
        ToolTip.delay: 500
        ToolTip.text: Accessible.name
        contentItem: IconImage {
            source: "qrc:/icons/clock.svg"
            sourceSize: Qt.size(12, 12)
            color: nowButton.hovered ? ThemeControls.AppTheme.text : ThemeControls.AppTheme.textFaint
            opacity: nowButton.enabled ? 1 : 0.4
        }
        background: Rectangle {
            radius: 4
            color: nowButton.hovered ? ThemeControls.AppTheme.controlHover : "transparent"
        }
        onClicked: root.edited(root.nowValue)
    }
}
