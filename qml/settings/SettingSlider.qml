import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls

// A label, a slider and its exact value on one row; in a narrow panel the
// label goes above them (a row leaving it under 90 px set it a word a line).
ColumnLayout {
    id: root
    readonly property alias voiceControl: slider
    readonly property real fieldWidth: root.suffix.length > 0 ? 82 : 70
    readonly property bool narrow: width - 132 - fieldWidth - 2 * controls.spacing < 90

    property string label
    // Its explanation in the Help panel (help/controls.json)
    property string helpId: ""
    property string value
    property bool running: false
    property string sliderObjectName: ""
    property string fieldObjectName:
        sliderObjectName.length > 0 ? sliderObjectName + "ValueField" : ""
    property real from: 0
    property real to: 100
    property real stepSize: 1
    property int decimals: 0
    property string suffix: ""
    readonly property bool boundedSlider: true
    readonly property real numericValue: {
        const parsed = Number(root.value)
        return Number.isFinite(parsed)
                ? Math.max(root.from, Math.min(root.to, parsed))
                : root.from
    }

    signal edited(string value)

    Layout.fillWidth: true
    spacing: 2

    function formatNumber(number) {
        let formatted = number.toFixed(Math.max(0, root.decimals))
        while (formatted.indexOf(".") >= 0 && formatted.endsWith("0"))
            formatted = formatted.slice(0, -1)
        if (formatted.endsWith("."))
            formatted = formatted.slice(0, -1)
        return formatted === "-0" ? "0" : formatted
    }

    Label {
        objectName: root.sliderObjectName.length > 0 ? root.sliderObjectName + "Label" : ""
        visible: root.narrow
        Layout.fillWidth: true
        text: root.label
        wrapMode: Text.WordWrap
    }

    RowLayout {
        id: controls
        Layout.fillWidth: true
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            spacing: 4

            Label {
                visible: !root.narrow
                Layout.fillWidth: true
                text: root.label
                wrapMode: Text.WordWrap
            }
        }

        ThemeControls.ThemedSlider {
            id: slider

            objectName: root.sliderObjectName
            Layout.preferredWidth: 132
            from: root.from
            to: root.to
            stepSize: root.stepSize
            snapMode: Slider.SnapAlways
            value: root.numericValue
            enabled: !root.running
            live: true
            onMoved: root.edited(root.formatNumber(value))
        }

        ThemeControls.SliderValueField {
            objectName: root.fieldObjectName
            Layout.preferredWidth: root.fieldWidth
            value: root.value
            from: root.from
            to: root.to
            suffix: root.suffix
            accessibleName: qsTr("%1 exact value").arg(root.label)
            enabled: !root.running
            onEdited: value => root.edited(value)
        }
    }
}
