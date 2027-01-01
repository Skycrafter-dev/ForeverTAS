import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

// A saved target's or condition's inputs: each a let of its script shown as
// a field or a slider; changing one rewrites that let line's value.
ColumnLayout {
    id: root

    property string script
    // its saved inputs [{name, as, min, max, unit}]
    property var inputs: []
    // the lines of the script they are in (a saved condition's block)
    property int fromLine: 1
    property int toLine: 0
    property bool running: false
    // whose map's boxes and shapes an input can choose from
    property var controller
    signal scriptEdited(string script)

    readonly property var values: ScriptBank.inputValues(script, inputs, fromLine, toLine)

    Layout.fillWidth: true
    spacing: 6

    Repeater {
        // (counted, not the list itself: a changed value keeps the rows, with
        // the slider or number box being dragged)
        model: root.values.length

        delegate: ColumnLayout {
            id: input
            required property int index
            readonly property var modelData: root.values[index] ?? {}
            readonly property bool slider: modelData.as === "slider"
            readonly property bool trigger: modelData.as === "trigger" && !!root.controller
            readonly property bool numeric: !isNaN(Number(modelData.value))
            readonly property string title: modelData.label ?? modelData.name ?? ""
            readonly property string label: modelData.unit ? title + " (" + modelData.unit + ")" : title
            Layout.fillWidth: true
            spacing: 0

            SettingSlider {
                visible: input.slider && input.numeric
                sliderObjectName: "scriptInputSlider_" + input.modelData.name
                label: input.label
                value: input.modelData.value ?? ""
                running: root.running
                from: Number(input.modelData.min ?? 0)
                to: Number(input.modelData.max ?? 100)
                stepSize: Math.max(0.001, Math.abs(Number(input.modelData.max) - Number(input.modelData.min)) / 200)
                decimals: 3
                onEdited: value => root.scriptEdited(
                              ScriptBank.setLet(root.script, input.modelData.name, value, root.fromLine, root.toLine))
            }
            SettingTextField {
                visible: !input.slider && input.numeric
                fieldObjectName: "scriptInputField_" + input.modelData.name
                label: input.label
                value: input.modelData.value ?? ""
                running: root.running
                integer: false
                decimals: 3
                dragStep: 0.1
                onEdited: value => root.scriptEdited(
                              ScriptBank.setLet(root.script, input.modelData.name, value, root.fromLine, root.toLine))
            }
            // one of the map's boxes and shapes
            Loader {
                active: input.trigger
                visible: active
                Layout.fillWidth: true
                sourceComponent: ColumnLayout {
                    spacing: 4
                    Label {
                        Layout.fillWidth: true
                        text: input.label
                        wrapMode: Text.WordWrap
                    }
                    StyledComboBox {
                        objectName: "scriptInputTrigger_" + input.modelData.name
                        Layout.fillWidth: true
                        model: root.controller.entryTriggers
                        textRole: "name"
                        valueRole: "condition"
                        selectedValue: input.modelData.value ?? ""
                        // (a name the map doesn't have: shown as written)
                        displayText: currentIndex >= 0 ? currentText : input.modelData.value ?? ""
                        enabled: !root.running
                        onActivated: root.scriptEdited(
                            ScriptBank.setLet(root.script, input.modelData.name, currentValue, root.fromLine, root.toLine))
                    }
                }
            }
            // a vector or an expression: as text
            RowLayout {
                visible: !input.numeric && !input.trigger
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    text: input.label
                }
                ThemeControls.ThemedTextField {
                    Layout.preferredWidth: 160
                    text: input.modelData.value ?? ""
                    enabled: !root.running
                    selectByMouse: true
                    font.family: "monospace"
                    onEditingFinished: root.scriptEdited(
                        ScriptBank.setLet(root.script, input.modelData.name, text, root.fromLine, root.toLine))
                }
            }
        }
    }
}
