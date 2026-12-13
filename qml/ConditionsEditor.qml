import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The Conditions: the rules typed one per line, and the list of the names
// they can read (Ctrl+Space completes the word typed). The Target panel's,
// and the Setups window's for a setup.
ColumnLayout {
    id: root

    required property var controller
    // nothing can be changed (another edit going on)
    property bool locked: false

    Layout.fillWidth: true
    spacing: 10

    ScrollView {
        id: conditionScriptScroll
        objectName: "conditionScriptScrollView"
        Layout.fillWidth: true
        Layout.preferredHeight: conditionScriptEdge.boxHeight
        Layout.bottomMargin: -parent.spacing
        clip: true
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        ScrollBar.vertical.policy: ScrollBar.AsNeeded

        // long lines wrap: the panel is narrow
        TextArea {
            id: conditionScriptArea
            objectName: "conditionScriptTextArea"
            width: conditionScriptScroll.availableWidth
            text: root.controller.conditionScript
            enabled: !root.controller.running && !root.locked
            selectByMouse: true
            wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
            textFormat: TextEdit.PlainText
            font.family: "monospace"
            font.pixelSize: 12
            color: enabled ? AppTheme.text
                           : AppTheme.disabledText
            placeholderText: enabled ? qsTr("No conditions") : ""
            Keys.onPressed: event => {
                if (event.key === Qt.Key_Space && (event.modifiers & Qt.ControlModifier)) {
                    conditionReference.complete()
                    event.accepted = true
                }
            }
            onTextChanged: {
                if (root.controller.conditionScript !== text)
                    root.controller.conditionScript = text
            }
            background: Rectangle {
                color: enabled ? AppTheme.surface
                               : AppTheme.disabledSurface
                border.width: 1
                border.color: conditionScriptArea.activeFocus
                              ? AppTheme.focus
                              : AppTheme.border
                radius: 6
            }
        }
    }
    BoxEdge {
        id: conditionScriptEdge
        objectName: "conditionScriptEdge"
        name: "conditions"
        usualHeight: 110
        box: conditionScriptScroll
    }
    Label {
        objectName: "emptyConditionsStatus"
        visible: !conditionScriptArea.enabled
                 && conditionScriptArea.text.trim().length === 0
        text: qsTr("No conditions")
        color: AppTheme.textMuted
    }
    ConditionReference {
        id: conditionReference
        objectName: "conditionReference"
        Layout.fillWidth: true
        controller: root.controller
        editor: conditionScriptArea
    }
}
