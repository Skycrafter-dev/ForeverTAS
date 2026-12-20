import QtQuick
import QtQuick.Controls
import ForeverTAS.Viewer 1.0
import QtQuick.Layouts
import ".." as ThemeControls

// Two to four choices side by side, the chosen one lit: all in view, one
// click each (where a drop-down would hide them).
GridLayout {
    id: root
    objectName: stripObjectName

    property string label
    // Its explanation in the Help panel (help/controls.json)
    property string helpId: ""
    property var options: []   // [{label, value}]
    property string value
    property bool running: false
    property string stripObjectName: ""
    signal selected(string value)

    // the label above the choices when both don't fit on one line
    readonly property bool stacked: label.length > 0 && width < titleWidth.advanceWidth + 2 + columnSpacing + choices.implicitWidth

    Layout.fillWidth: true
    Layout.minimumWidth: choices.implicitWidth
    columns: stacked ? 1 : 2
    columnSpacing: 10
    rowSpacing: 4

    // (the label's width on one line, whatever it is wrapped to)
    TextMetrics {
        id: titleWidth
        font: title.font
        text: root.label
    }
    Label {
        id: title
        visible: root.label.length > 0
        Layout.fillWidth: true
        text: root.label
        wrapMode: Text.WordWrap
    }
    Rectangle {
        id: choices
        Layout.fillWidth: root.label.length === 0 || root.stacked
        implicitWidth: strip.implicitWidth + 4
        implicitHeight: Density.compact ? 24 : 30
        radius: 8
        color: ThemeControls.AppTheme.field
        border.width: 1
        border.color: ThemeControls.AppTheme.fieldBorder

        RowLayout {
            id: strip
            anchors.fill: parent
            anchors.margins: 2
            spacing: 2

            Repeater {
                model: root.options
                delegate: ThemeControls.ThemedButton {
                    required property var modelData
                    objectName: root.stripObjectName + "_" + modelData.value
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    implicitHeight: Density.compact ? 20 : 26
                    leftPadding: 10
                    rightPadding: 10
                    topPadding: 2
                    bottomPadding: 2
                    text: modelData.label
                    font.pixelSize: 12
                    flat: modelData.value !== root.value
                    highlighted: modelData.value === root.value
                    enabled: !root.running
                    Accessible.checked: highlighted
                    onClicked: if (modelData.value !== root.value) root.selected(modelData.value)
                }
            }
        }
    }
}
