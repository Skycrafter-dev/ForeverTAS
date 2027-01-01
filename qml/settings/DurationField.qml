import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

ColumnLayout {
    id: root
    objectName: fieldObjectName + "Editor"
    property string value: ""
    property alias label: editor.label
    property alias running: editor.running
    property alias fieldObjectName: editor.fieldObjectName
    property alias captureVisible: editor.captureVisible
    property alias captureEnabled: editor.captureEnabled
    property alias captureValue: editor.captureValue
    property alias captureToolTip: editor.captureToolTip
    property alias dragStep: editor.dragStep
    property alias minimum: editor.minimum
    property alias maximum: editor.maximum
    property alias liveScrub: editor.liveScrub
    property alias helpId: editor.helpId
    property alias leading: editor.leading
    readonly property var parsed: DurationDisplay.parse(value)
    readonly property string errorText: /^\d+$/.test(value) && parsed.valid
        ? "" : parsed.error || qsTr("Invalid millisecond value.")
    signal edited(string value)
    Layout.fillWidth: true
    spacing: 2

    SettingTextField {
        id: editor
        value: DurationDisplay.format(root.value, DurationDisplay.unit)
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
        onEdited: value => {
            const result = DurationDisplay.parse(value)
            root.edited(result.valid ? result.milliseconds : value)
        }
    }
    Label {
        Layout.fillWidth: true
        visible: text.length > 0
        text: root.errorText
        color: ThemeControls.AppTheme.error
        wrapMode: Text.WordWrap
        font.pixelSize: 11
    }
}
