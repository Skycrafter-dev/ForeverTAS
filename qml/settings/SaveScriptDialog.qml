import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

// Saves a script as a custom target or a condition, for every map: a name,
// and which of its lets show as inputs (a field or a slider); the others stay
// in the script, there only to write it.
ThemeControls.GlassDialog {
    id: dialog
    objectName: "saveScriptDialog"

    // "target" or "condition"
    property string kind: "target"
    property string script: ""
    property string name: ""
    property bool editingCondition: false
    // The saved entry it was opened for: saving under its own name updates it.
    property string ownName: ""
    // The other saved entry the typed name already names ("": none).
    readonly property string takenName: {
        const saved = dialog.kind === "target" ? ScriptBank.targets : ScriptBank.conditions
        const typed = nameField.text.trim().toLowerCase()
        const taken = saved.find(row => row.name.toLowerCase() === typed)
        return taken && typed !== dialog.ownName.toLowerCase() ? taken.name : ""
    }
    // The typed name is one of the targets that come with the app.
    readonly property bool builtInName: kind === "target" && ScriptBank.item("target", nameField.text.trim()).builtIn !== undefined
    property var referenceController: null
    property string originalScript: ""
    property var originalInputs: []
    property var retainedInputs: []
    function refreshEditedInputs(rules) {
        // Keep choices if typing briefly removes a let (e.g. select-all or
        // a half-written line). Only lets present at save are actually stored.
        const byName = new Map()
        for (const row of retainedInputs) byName.set(row.name, row)
        for (const row of draft) byName.set(row.name, row)
        retainedInputs = Array.from(byName.values())
        draft = ScriptBank.draftInputs(rules, retainedInputs)
    }
    property var draft: []
    // called with the saved name
    signal saved(string name)

    function openFor(kind, script, name) {
        dialog.editingCondition = false
        dialog.kind = kind
        dialog.script = script
        dialog.name = name
        const existing = ScriptBank.item(kind, name)
        dialog.ownName = existing.builtIn === undefined ? existing.name ?? "" : ""
        dialog.draft = ScriptBank.draftInputs(script, existing.inputs ?? [])
        nameField.text = existing.builtIn === undefined ? name : ""
        open()
    }

    function editCondition(item) {
        openFor("condition", item.script, item.name)
        originalScript = item.script
        originalInputs = item.inputs ?? []
        retainedInputs = originalInputs
        editingCondition = true
    }
    // A tile in a different window can remove or replace this entry while the
    // editor is open. Do not silently recreate or overwrite that newer entry.
    readonly property bool unchangedDefinition: {
        if (!editingCondition) return true
        const current = ScriptBank.conditions.find(row => row.name.toLowerCase() === name.toLowerCase())
        return !!current && current.script === originalScript
               && JSON.stringify(current.inputs ?? []) === JSON.stringify(originalInputs)
    }

    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(editingCondition ? 660 : 520, parent ? Math.max(200, parent.width - 32) : 520)
    height: Math.min(implicitHeight, parent ? Math.max(140, parent.height - 32) : implicitHeight)
    modal: true
    title: editingCondition ? qsTr("Edit %1").arg(name) : kind === "target" ? qsTr("Save as a target") : qsTr("Save as a condition")

    contentItem: ColumnLayout {
        spacing: 10

        ScrollView {
            id: bodyScroll
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 60
            Layout.preferredHeight: fields.implicitHeight
            contentWidth: availableWidth
            clip: true
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
            ColumnLayout {
                id: fields
                width: bodyScroll.availableWidth
                spacing: 10
                RowLayout {
                    Layout.fillWidth: true
                    Label { text: qsTr("Name"); color: ThemeControls.AppTheme.text }
                    ThemeControls.ThemedTextField {
                        id: nameField
                        objectName: "saveScriptName"
                        readOnly: dialog.editingCondition
                        Layout.fillWidth: true
                        selectByMouse: true
                        color: ThemeControls.AppTheme.text
                        placeholderTextColor: ThemeControls.AppTheme.textFaint
                        background: Rectangle { color: ThemeControls.AppTheme.field; border.width: 1; border.color: nameField.activeFocus ? ThemeControls.AppTheme.focus : ThemeControls.AppTheme.fieldBorder; radius: 6 }
                        placeholderText: dialog.kind === "target" ? qsTr("Into the gap fast") : qsTr("Stays on the road")
                    }
                }
                Label {
                    objectName: "saveScriptNameTaken"
                    visible: dialog.takenName.length > 0
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: ThemeControls.AppTheme.warning
                    text: dialog.kind === "target"
                          ? qsTr("A target named %1 is already saved. Replace overwrites it.").arg(dialog.takenName)
                          : qsTr("A condition named %1 is already saved. Replace overwrites it.").arg(dialog.takenName)
                }
                Label {
                    objectName: "saveScriptNameBuiltIn"
                    visible: dialog.builtInName
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: ThemeControls.AppTheme.warning
                    text: qsTr("%1 comes with ForeverTAS. Choose another name.").arg(nameField.text.trim())
                }
                Label {
                    visible: dialog.editingCondition
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    color: ThemeControls.AppTheme.textMuted
                    text: dialog.unchangedDefinition
                          ? qsTr("Changes apply the next time this condition is added on any map. Rules already in a search stay as they are.")
                          : qsTr("This saved condition changed or was deleted. Close and reopen it before saving.")
                }
                Loader {
                    // No hidden extra property trees / editors on startup.
                    objectName: "savedConditionEditorLoader"
                    active: dialog.editingCondition && dialog.visible
                    visible: active
                    Layout.fillWidth: true
                    Layout.preferredHeight: item ? item.implicitHeight : 0
                    sourceComponent: ThemeControls.ConditionRuleEditor {
                        savedDraft: true
                        controller: dialog.referenceController
                        value: dialog.script
                        referenceHeight: 160
                        onEdited: value => {
                            if (!dialog.editingCondition || dialog.script === value) return
                            dialog.script = value
                            dialog.refreshEditedInputs(value)
                        }
                    }
                }
                Label {
                    Layout.fillWidth: true
                    visible: dialog.draft.length > 0
                    wrapMode: Text.WordWrap
                    color: ThemeControls.AppTheme.textMuted
                    font.pixelSize: 12
                    text: qsTr("Numbers named in your script (like let speed = 300). Pick the ones you want to change each time you use it.")
                }
                Repeater {
                    model: dialog.draft
                    delegate: ColumnLayout {
                        id: row
                        required property var modelData
                        required property int index
                        Layout.fillWidth: true
                        spacing: 4

                        ChoiceStrip {
                            label: row.modelData.name + " = " + row.modelData.value
                            stripObjectName: "saveScriptAs_" + row.modelData.name
                            options: row.modelData.named ? [{ label: qsTr("Fixed"), value: "script" },
                                                            { label: qsTr("Box or shape"), value: "trigger" }]
                                                         : [{ label: qsTr("Fixed"), value: "script" },
                                                            { label: qsTr("Number box"), value: "field" },
                                                            { label: qsTr("Slider"), value: "slider" }]
                            value: row.modelData.as
                            onSelected: value => dialog.draft = ScriptBank.withDraft(dialog.draft, row.index, "as", value)
                        }
                        RowLayout {
                            visible: row.modelData.as === "slider"
                            Layout.fillWidth: true
                            Label { text: qsTr("From") }
                            ThemeControls.ThemedTextField {
                                Layout.preferredWidth: 80
                                inputMethodHints: Qt.ImhFormattedNumbersOnly
                                validator: RegularExpressionValidator { regularExpression: /^[+-]?(?:[0-9]+(?:[.,][0-9]*)?|[.,][0-9]+)(?:[eE][+-]?[0-9]+)?$/ }
                                text: row.modelData.min
                                selectByMouse: true
                                onEditingFinished: dialog.draft = ScriptBank.withDraft(dialog.draft, row.index, "min", text)
                            }
                            Label { text: qsTr("to") }
                            ThemeControls.ThemedTextField {
                                Layout.preferredWidth: 80
                                inputMethodHints: Qt.ImhFormattedNumbersOnly
                                validator: RegularExpressionValidator { regularExpression: /^[+-]?(?:[0-9]+(?:[.,][0-9]*)?|[.,][0-9]+)(?:[eE][+-]?[0-9]+)?$/ }
                                text: row.modelData.max
                                selectByMouse: true
                                onEditingFinished: dialog.draft = ScriptBank.withDraft(dialog.draft, row.index, "max", text)
                            }
                            Item { Layout.fillWidth: true }
                        }
                        RowLayout {
                            visible: row.modelData.as !== "script" && row.modelData.as !== "trigger"
                            Layout.fillWidth: true
                            Label { text: qsTr("Unit") }
                            ThemeControls.ThemedTextField {
                                Layout.preferredWidth: 80
                                text: row.modelData.unit ?? ""
                                placeholderText: qsTr("km/h")
                                selectByMouse: true
                                onEditingFinished: dialog.draft = ScriptBank.withDraft(dialog.draft, row.index, "unit", text)
                            }
                            Item { Layout.fillWidth: true }
                        }
                    }
                }
            }
        }
        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            ThemeControls.ThemedButton {
                objectName: "cancelSaveScriptButton"
                text: qsTr("Cancel")
                onClicked: dialog.close()
            }
            ThemeControls.ThemedButton {
                objectName: "saveScriptButton"
                text: dialog.takenName.length > 0 ? qsTr("Replace") : qsTr("Save")
                highlighted: true
                enabled: nameField.text.trim().length > 0 && !dialog.builtInName && (!dialog.editingCondition
                         || (dialog.unchangedDefinition && ScriptBank.conditionBody(dialog.script).trim().length > 0))
                onClicked: {
                    const name = nameField.text.trim()
                    const script = dialog.kind === "target" ? ScriptBank.withHeader(dialog.script, name) : ScriptBank.conditionBody(dialog.script)
                    ScriptBank.save(dialog.kind, name, script, ScriptBank.inputsOf(dialog.draft))
                    dialog.close()
                    dialog.saved(name)
                }
            }
        }
    }
}
