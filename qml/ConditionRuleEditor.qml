import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ForeverTAS.Viewer 1.0

// One real rule editor for the live run and for a detached saved template.
// The controller supplies read-only reference metadata; only the owner of
// the draft decides where edits go. Completion must never write to a run
// merely because that run furnished the property catalogue.
ColumnLayout {
    id: root
    required property var controller
    required property string value
    property bool writable: true
    property bool pendingVoice: false
    property bool savedDraft: false
    property real referenceHeight: 240
    property alias editor: conditionScriptArea
    signal edited(string value)
    Layout.fillWidth: true
    spacing: 10

    ScrollView {
        id: conditionScriptScroll
        objectName: root.savedDraft ? "savedConditionRulesScroll" : "conditionScriptScrollView"
        Layout.fillWidth: true
        Layout.preferredHeight: conditionScriptEdge.boxHeight
        Layout.minimumHeight: 48
        Layout.bottomMargin: -root.spacing
        contentWidth: availableWidth
        clip: true
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        ScrollBar.vertical.policy: ScrollBar.AsNeeded

        // long lines wrap: the panel is narrow
        ThemedTextArea {
            id: conditionScriptArea
            objectName: root.savedDraft ? "savedConditionRulesField" : "conditionScriptTextArea"
            Accessible.name: qsTr("Condition rules")
            width: conditionScriptScroll.availableWidth
            height: Math.max(conditionScriptEdge.boxHeight, implicitHeight)
            padding: 8
            text: root.value
            readOnly: root.pendingVoice
            Accessible.description: readOnly ? qsTr("Pending voice condition, not saved yet") : ""
            enabled: root.writable
            selectByMouse: true
            wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
            textFormat: TextEdit.PlainText
            font.family: "monospace"
            font.pixelSize: 12
            color: enabled ? AppTheme.text
                           : AppTheme.disabledText
            selectionColor: AppTheme.selection
            selectedTextColor: AppTheme.text
            placeholderTextColor: AppTheme.textFaint
            placeholderText: enabled ? qsTr("No conditions") : ""
            Keys.onPressed: event => {
                if (event.key === Qt.Key_Space && (event.modifiers & Qt.ControlModifier)) {
                    conditionReference.complete()
                    event.accepted = true
                }
            }
            onTextChanged: {
                if (!root.pendingVoice && root.value !== text) root.edited(text)
            }
            background: Rectangle {
                color: conditionScriptArea.enabled ? AppTheme.field
                               : AppTheme.disabledSurface
                border.width: 1
                border.color: conditionScriptArea.activeFocus
                              ? AppTheme.focus
                              : AppTheme.fieldBorder
                radius: 6
            }
        }
    }
    BoxEdge {
        id: conditionScriptEdge
        objectName: root.savedDraft ? "savedConditionScriptEdge" : "conditionScriptEdge"
        name: root.savedDraft ? "saved-condition-rules" : "conditions"
        usualHeight: 110
        box: conditionScriptScroll
    }
    Label {
        objectName: root.savedDraft ? "emptySavedConditionsStatus" : "emptyConditionsStatus"
        visible: !conditionScriptArea.enabled
                 && conditionScriptArea.text.trim().length === 0
        text: qsTr("No conditions")
        color: AppTheme.textMuted
    }
    ConditionReference {
        id: conditionReference
        objectName: root.savedDraft ? "savedConditionReference" : "conditionReference"
        listHeight: root.referenceHeight
        Layout.fillWidth: true
        controller: root.controller
        editor: conditionScriptArea
    }
}
