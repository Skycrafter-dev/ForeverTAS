import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0
import "settings" as Settings

// The Conditions: the rules typed one per line, and the list of the names
// they can read (Ctrl+Space completes the word typed). The Conditions panel's,
// and the Setups window's for a setup. Saved conditions show above as chips
// (each a block of the rules, from `#: Name` to `#:`): a click shows its
// inputs, × takes it out; "Saved condition" adds one, "Save as a condition"
// keeps the rules for every map.
ColumnLayout {
    id: root

    required property var controller
    // nothing can be changed (another edit going on)
    property bool locked: false
    property string pendingVoiceLine: ""
    property alias voiceConditionEditor: rules.editor
    readonly property string displayedVoice: {
        const existing = root.controller.conditionRules
        if (!pendingVoiceLine || existing.split("\n").includes(pendingVoiceLine)) return existing
        return existing && !existing.endsWith("\n") ? existing + "\n" + pendingVoiceLine : existing + pendingVoiceLine
    }

    Layout.fillWidth: true
    spacing: 10

    readonly property string script: root.controller.conditionRules
    readonly property var blocks: ScriptBank.blocks(script)
    property string openBlock: ""
    property int openBlockIndex: -1
    readonly property string blockOrder: JSON.stringify(blocks.map(row => row.name))
    onBlockOrderChanged: {openBlockIndex=-1;openBlock=""}
    readonly property var openItem: ScriptBank.conditions.find(row => row.name.toLowerCase() === openBlock.toLowerCase()) ?? ({})
    property bool libraryOpen: false
    function showRules() {
        rules.editor.text = Qt.binding(() => rules.value)
    }
    function addCondition(item) {
        if (controller.running || locked) return
        controller.conditionRules = ScriptBank.withBlock(script, item.name, item.script)
    }

    Flow {
        objectName: "savedConditions"
        Layout.fillWidth: true
        spacing: 4

        Repeater {
            model: root.blocks
            delegate: ThemedButton {
                id: usedChip
                required property var modelData
                required property int index
                objectName: "savedCondition_" + modelData.name
                implicitHeight: 28
                leftPadding: 10
                rightPadding: 6
                topPadding: 2
                bottomPadding: 2
                font.pixelSize: 12
                highlighted: root.openBlockIndex === index && root.openBlock === modelData.name
                enabled: !root.locked
                text: modelData.name
                onClicked: {
                    if(root.openBlockIndex===index){root.openBlockIndex=-1;root.openBlock=""}
                    else {root.openBlock=modelData.name;root.openBlockIndex=index}
                }
                contentItem: RowLayout {
                    spacing: 6
                    Label {
                        text: parent.parent.text
                        font: parent.parent.font
                        color: parent.parent.highlighted ? AppTheme.textOnAccent : AppTheme.text
                    }
                    ThemedIconButton {
                        objectName: "removeSavedCondition"
                        Layout.preferredWidth: 18; Layout.preferredHeight: 18
                        leftPadding: 2; rightPadding: 2; topPadding: 2; bottomPadding: 2
                        enabled: !root.controller.running && !root.locked
                        icon.source: "qrc:/icons/x.svg"
                        icon.width: 12; icon.height: 12
                        icon.color: usedChip.highlighted ? AppTheme.textOnAccent : AppTheme.textMuted
                        background: Item {}
                        Accessible.name: qsTr("Remove %1 from these rules").arg(usedChip.modelData.name)
                        ToolTip.visible: hovered; ToolTip.text: Accessible.name
                        onClicked: root.controller.conditionRules = ScriptBank.withoutBlock(
                                       root.script, usedChip.modelData.fromLine, usedChip.modelData.toLine)
                    }
                }
            }
        }
        ThemedButton {
            id: addSaved
            objectName: "addSavedConditionButton"
            implicitHeight: 28
            font.pixelSize: 12
            text: root.libraryOpen ? qsTr("Hide saved conditions") : qsTr("Saved conditions…")
            ToolTip.visible: hovered; ToolTip.text: qsTr("Add, edit or delete a saved condition")
            enabled: !root.controller.running && !root.locked && ScriptBank.conditions.length > 0
            Accessible.checkable: true
            Accessible.checked: root.libraryOpen
            onClicked: root.libraryOpen = !root.libraryOpen
        }
        ThemedButton {
            objectName: "saveConditionButton"
            implicitHeight: 28
            font.pixelSize: 12
            text: qsTr("Save as a condition…")
            enabled: !root.controller.running && !root.locked && root.script.trim().length > 0
            onClicked: saveDialog.openFor("condition", root.script, "")
        }
    }
    SavedConditionLibrary {
        Layout.fillWidth: true
        visible: root.libraryOpen && ScriptBank.conditions.length > 0
        controller: root.controller
        appliedBlocks: root.blocks
        locked: root.locked
        onAddRequested: item => root.addCondition(item)
        onEditRequested: item => saveDialog.editCondition(item)
    }
    Settings.SaveScriptDialog {
        id: saveDialog
        referenceController: root.controller
        // Never allow a pending edit to cross to a different document.
        onAboutToShow: closeIfLocked()
        function closeIfLocked() {
            if (root.controller.running || root.locked) close()
        }
    }
    Connections {
        target: root.controller
        ignoreUnknownSignals: true
        function onRunningChanged() { saveDialog.closeIfLocked() }
    }
    onLockedChanged: if (locked && saveDialog.visible) saveDialog.close()
    onControllerChanged: if (saveDialog && saveDialog.visible) saveDialog.close()
    // the open saved condition's inputs (its block's let lines)
    Repeater {
        model: root.blocks
        delegate: Settings.ScriptInputs {
            required property var modelData
            required property int index
            visible: index === root.openBlockIndex && modelData.name === root.openBlock
            script: root.script
            inputs: visible ? (root.openItem.inputs ?? []) : []
            fromLine: modelData.fromLine
            toLine: modelData.toLine
            running: root.controller.running || root.locked
            onScriptEdited: script => root.controller.conditionRules = script
        }
    }

    ConditionRuleEditor {
        id: rules
        controller: root.controller
        value: root.displayedVoice
        writable: !root.controller.running && !root.locked
        pendingVoice: root.pendingVoiceLine.length > 0
        onEdited: value => {
            if (!root.pendingVoiceLine && root.controller.conditionRules !== value) {
                root.controller.conditionRules = value
                // (an anti-trigger's line pasted here goes to their list)
                if (root.controller.conditionRules !== value)
                    Qt.callLater(root.showRules)
            }
        }
    }
}
