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
    // Keep the labels of wider choices readable in a narrow dock.
    property bool wrapChoices: false
    readonly property int choiceHeight: Density.compact ? 20 : 26
    readonly property int inset: 2
    readonly property int gap: 2
    readonly property int choicePadding: 10
    readonly property real preferredChoicesWidth:
        wrapChoices ? choiceWidthFor(options.length) + inset * 2 : choices.implicitWidth
    readonly property real minimumChoicesWidth:
        wrapChoices ? choiceWidthFor(1) + inset * 2 : preferredChoicesWidth

    function choiceWidthFor(count) {
        const widths = Array(Math.max(1, count)).fill(0)
        for (let i = 0; i < options.length; ++i) {
            const col = i % widths.length
            const width = Math.ceil(choiceFont.advanceWidth(options[i].label)) + 2 * choicePadding
            widths[col] = Math.max(widths[col], width)
        }
        return widths.reduce((a, b) => a + b, 0) + gap * (widths.length - 1)
    }
    function columnsThatFit(width) {
        let count = Math.max(1, options.length)
        if (!wrapChoices) return count
        while (count > 1 && choiceWidthFor(count) > width) --count
        return count
    }
    FontMetrics {
        id: choiceFont
        font.pixelSize: 12
    }
    signal selected(string value)

    // the label above the choices when both don't fit on one line
    readonly property bool stacked: label.length > 0 && width < titleWidth.advanceWidth + 2 + columnSpacing + preferredChoicesWidth

    Layout.fillWidth: true
    Layout.minimumWidth: minimumChoicesWidth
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
        implicitWidth: root.wrapChoices ? root.preferredChoicesWidth : strip.implicitWidth + root.inset * 2
        Layout.minimumWidth: root.wrapChoices ? root.minimumChoicesWidth : 0
        readonly property int rows: Math.max(1, Math.ceil(root.options.length / strip.columns))
        implicitHeight: root.choiceHeight * rows + root.gap * (rows - 1) + root.inset * 2
        radius: 8
        color: ThemeControls.AppTheme.field
        border.width: 1
        border.color: ThemeControls.AppTheme.fieldBorder

        GridLayout {
            id: strip
            anchors.fill: parent
            anchors.margins: root.inset
            columns: root.columnsThatFit(choices.width - 2 * root.inset)
            columnSpacing: root.gap
            rowSpacing: root.gap

            Repeater {
                model: root.options
                delegate: ThemeControls.ThemedButton {
                    required property var modelData
                    required property int index
                    objectName: root.stripObjectName + "_" + modelData.value
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    // A final choice on its own row uses the whole strip.
                    Layout.columnSpan: root.wrapChoices && index === root.options.length - 1
                                       && index % strip.columns === 0 ? strip.columns : 1
                    implicitHeight: root.choiceHeight
                    leftPadding: root.choicePadding
                    rightPadding: root.choicePadding
                    topPadding: 2
                    bottomPadding: 2
                    text: modelData.label
                    font: choiceFont.font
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
