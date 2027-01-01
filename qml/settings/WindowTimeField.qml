import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

// One end of a time window, typed in the time units chosen (whole ticks),
// compact for a window's header, with a clock button that sets it to the time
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
    // the clock button's side: smaller in a low or narrow field, so the time still fits
    readonly property real nowSize: Math.max(18, Math.min(24, height - 4, width - 57))
    readonly property var parsed: DurationDisplay.parse(value)
    readonly property string parsedMs: parsed.valid ? parsed.milliseconds : "0"
    readonly property string errorText: /^\d+$/.test(value) && parsed.valid
        ? "" : parsed.error || qsTr("Invalid millisecond value.")
    signal edited(string value)

    implicitWidth: field.implicitWidth
    implicitHeight: field.implicitHeight
    // narrower when the row is (without its drag arrow below 92 px)
    Layout.fillWidth: true
    Layout.preferredWidth: 104
    Layout.minimumWidth: 70
    Layout.maximumWidth: 104

    ScrubNumberField {
        id: field
        objectName: root.fieldObjectName
        anchors.fill: parent
        leftPadding: root.width < 92 ? 5 : 18
        scrubLabel: root.width < 92 ? "" : "↔"
        rightPadding: root.nowValue.length > 0 ? root.nowSize + (root.width < 92 ? 3 : 6) : 8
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
        objectName: root.fieldObjectName + "Now"
        visible: root.nowValue.length > 0
        anchors.right: parent.right
        anchors.rightMargin: 2
        anchors.verticalCenter: parent.verticalCenter
        width: root.nowSize
        height: root.nowSize
        leftPadding: Math.round(root.nowSize / 6)
        rightPadding: leftPadding
        topPadding: leftPadding
        bottomPadding: leftPadding
        enabled: root.nowEnabled && !root.running
        hoverEnabled: true
        focusPolicy: Qt.NoFocus
        Accessible.name: qsTr("Set to the time shown")
        ToolTip.visible: hovered
        ToolTip.delay: 500
        ToolTip.text: Accessible.name
        contentItem: IconImage {
            source: "qrc:/icons/clock.svg"
            sourceSize: Qt.size(nowButton.availableWidth, nowButton.availableHeight)
            color: ThemeControls.AppTheme.text
            opacity: nowButton.enabled ? 1 : 0.4
        }
        onClicked: root.edited(root.nowValue)
    }
}
