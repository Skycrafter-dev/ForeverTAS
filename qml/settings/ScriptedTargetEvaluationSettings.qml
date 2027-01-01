import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import ".." as ThemeControls
import ForeverTAS.Viewer 1.0

ColumnLayout {
    id: root

    objectName: "scriptedTargetEvaluationSettings"
    property var controller
    property var viewer
    readonly property var settings: controller.evaluationTargetSettings
    readonly property string script: settings["script"] ?? ""
    // a saved target: its name (the script's `#: Name` line) and inputs
    readonly property string savedName: ScriptBank.headerName(script)
    readonly property var saved: savedName.length > 0 ? ScriptBank.item("target", savedName) : ({})
    readonly property bool isSaved: saved.name !== undefined
    // one that comes with the app
    readonly property bool isBuiltIn: saved.builtIn !== undefined
    property bool showScript: false

    Layout.fillWidth: true
    spacing: 8

    TimeWindowSettings {
        chainController: root.controller
        chainKey: "target"
        zeroEndIsSearchEnd: true
        settings: root.settings
        updateSetting: (key, value) => root.controller.setEvaluationTargetSetting(key, value)
        running: root.controller.running
        viewer: root.viewer
    }

    // one that comes with the app: what it finds, and its kinds
    Label {
        objectName: "builtInTargetDescription"
        Layout.fillWidth: true
        visible: root.isBuiltIn
        text: root.saved.description ?? ""
        color: ThemeControls.AppTheme.textMuted
        wrapMode: Text.WordWrap
        font.pixelSize: 11
    }
    ChoiceStrip {
        visible: root.isBuiltIn && options.length > 1
        stripObjectName: "builtInTargetKind"
        helpId: "builtInTargetKind"
        options: root.saved.kinds ?? []
        value: root.saved.name ?? ""
        running: root.controller.running
        wrapChoices: true
        onSelected: value => root.controller.setEvaluationTargetSetting(
                        "script", ScriptBank.withBuiltInKind(root.script, value))
    }

    // a saved target: its inputs, its script one click away
    ScriptInputs {
        objectName: "savedTargetInputs"
        visible: root.isSaved
        script: root.script
        inputs: root.saved.inputs ?? []
        controller: root.controller
        running: root.controller.running
        onScriptEdited: script => root.controller.setEvaluationTargetSetting("script", script)
    }
    Label {
        Layout.fillWidth: true
        visible: root.isSaved && (root.saved.inputs ?? []).length === 0
        text: qsTr("No inputs: it is used as written.")
        color: ThemeControls.AppTheme.textFaint
        font.pixelSize: 11
    }
    RowLayout {
        Layout.fillWidth: true
        ThemeControls.ThemedButton {
            objectName: "editSavedTargetScriptButton"
            visible: root.isSaved
            text: root.showScript ? qsTr("Hide its script") : qsTr("Its script")
            onClicked: root.showScript = !root.showScript
        }
        Item { Layout.fillWidth: true }
        ThemeControls.ThemedButton {
            objectName: "saveTargetButton"
            text: root.isSaved && !root.isBuiltIn ? qsTr("Save changes…") : qsTr("Save as a target…")
            enabled: !root.controller.running && root.script.trim().length > 0
            onClicked: saveDialog.openFor("target", root.script, root.savedName)
        }
    }
    SaveScriptDialog {
        id: saveDialog
        onSaved: name => root.controller.setEvaluationTargetSetting("script", ScriptBank.withHeader(root.script, name))
    }

    RowLayout {
        Layout.fillWidth: true
        visible: !root.isSaved || root.showScript

        Label {
            Layout.fillWidth: true
            text: qsTr("Target script")
            font.weight: Font.Medium
        }

        ThemeControls.ThemedToolButton {
            objectName: "weightedTargetHelpButton"
            text: qsTr("Weights")
            Accessible.name: qsTr("How to weight several target measures")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: Manual.open("targets#weighted-combinations")
        }

        ThemeControls.ThemedToolButton {
            text: "?"
            Accessible.name: qsTr("Target script syntax")
            ToolTip.visible: hovered
            ToolTip.text: qsTr("One directive per line: min EXPRESSION, max EXPRESSION, or target VALUE EXPRESSION. Lines starting with # are comments. For example: max kmh(car.speed)")
        }
    }

    ScrollView {
        id: scriptScroll
        visible: !root.isSaved || root.showScript
        Layout.fillWidth: true
        Layout.preferredHeight: scriptEdge.boxHeight
        Layout.bottomMargin: -parent.spacing
        clip: true
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        ScrollBar.vertical.policy: ScrollBar.AsNeeded

        // long lines wrap: the panel is narrow
        ThemeControls.ThemedTextArea {
            id: scriptArea
            objectName: "scriptedTargetTextArea"
            width: scriptScroll.availableWidth
            text: root.settings["script"] ?? ""
            enabled: !root.controller.running
            selectByMouse: true
            wrapMode: TextEdit.WrapAtWordBoundaryOrAnywhere
            textFormat: TextEdit.PlainText
            font.family: "monospace"
            font.pixelSize: 12
            color: enabled ? ThemeControls.AppTheme.text
                           : ThemeControls.AppTheme.disabledText
            placeholderText: qsTr("max kmh(car.speed)")
            Keys.onPressed: event => {
                if (event.key === Qt.Key_Space && (event.modifiers & Qt.ControlModifier)) {
                    reference.complete()
                    event.accepted = true
                }
            }
            onTextChanged: {
                if (root.settings["script"] !== text)
                    root.controller.setEvaluationTargetSetting("script", text)
            }
            background: Rectangle {
                color: parent.enabled ? ThemeControls.AppTheme.surface
                                      : ThemeControls.AppTheme.disabledSurface
                border.width: 1
                border.color: parent.activeFocus
                              ? ThemeControls.AppTheme.focus
                              : ThemeControls.AppTheme.border
                radius: 6
            }
        }
    }
    ThemeControls.BoxEdge {
        id: scriptEdge
        visible: scriptScroll.visible
        objectName: "scriptedTargetEdge"
        name: "scriptedTarget"
        usualHeight: 160
        box: scriptScroll
    }

    ThemeControls.ConditionReference {
        id: reference
        objectName: "customTargetReference"
        controller: root.controller
        editor: scriptArea
        customTarget: true
    }

    Label {
        Layout.fillWidth: true
        visible: root.controller.validationMessage.startsWith("Custom target")
        text: root.controller.validationMessage
        color: ThemeControls.AppTheme.error
        wrapMode: Text.WordWrap
        font.pixelSize: 11
    }
}
