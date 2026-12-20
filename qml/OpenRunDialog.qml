import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Opening a replay or a map (later a run code too): which TAS it goes to
// (a new one, or an existing one of the map: its base becomes the run's
// inputs) and which tab shows it (a new one or this one). plan is what
// TabManager.prepareOpen read.
GlassDialog {
    id: dialog
    objectName: "openRunDialog"
    required property var tabs
    property var plan: ({})
    // "new" or a TAS id
    property string tasChoice: "new"
    property bool inNewTab: true
    readonly property bool hasInputs: plan.hasInputs === true
    readonly property var tases: plan.tases ?? []
    readonly property bool askTab: plan.activeTabEmpty !== true
    readonly property bool thisTabBusy: plan.activeTabSearching === true
    // what is opened, as the choices name it (a replay by default; TAS together: "Bob's best"...)
    readonly property string runLabel: plan.runLabel ?? ""

    // the name the new TAS gets
    readonly property string newName: (plan.mapKey ?? "").length > 0 ? tabs.freeTasName(plan.mapKey, plan.name ?? "") : ""

    title: runLabel.length > 0 ? qsTr("Open %1").arg(runLabel)
           : hasInputs ? qsTr("Open the replay %1").arg(plan.name ?? "") : qsTr("Open the map %1").arg(plan.name ?? "")
    modal: true
    width: 440

    function show(newPlan) {
        plan = newPlan
        // (opening a map you have TASes of: the one it names, else a new one)
        tasChoice = (newPlan.defaultTas ?? "").length > 0 ? newPlan.defaultTas : "new"
        inNewTab = !(newPlan.activeTabEmpty === true) || newPlan.activeTabSearching === true
        open()
    }

    contentItem: ColumnLayout {
        spacing: 10

        Label {
            Layout.fillWidth: true
            text: qsTr("Map: %1").arg(dialog.plan.mapName ?? "")
            color: AppTheme.textMuted
            elide: Text.ElideRight
        }

        Label {
            visible: dialog.tases.length > 0
            text: qsTr("TAS")
            font.weight: Font.Medium
            color: AppTheme.text
        }
        ButtonGroup { id: tasGroup }
        ThemedRadioButton {
            objectName: "openAsNewTas"
            visible: dialog.tases.length > 0
            ButtonGroup.group: tasGroup
            text: (dialog.runLabel.length > 0 && dialog.hasInputs ? qsTr("A new TAS from %1").arg(dialog.runLabel)
                   : dialog.hasInputs ? qsTr("A new TAS from this replay") : qsTr("A new TAS from the start of the map"))
                  + (dialog.newName.length > 0 ? qsTr(", named %1").arg(dialog.newName) : "")
            checked: dialog.tasChoice === "new"
            onClicked: dialog.tasChoice = "new"
        }
        Repeater {
            model: dialog.tases
            delegate: ThemedRadioButton {
                required property var modelData
                objectName: "openInTas_" + modelData.id
                Layout.fillWidth: true
                ButtonGroup.group: tasGroup
                // inputs only go into a TAS that starts the same (its validation seed)
                enabled: modelData.sameStart !== false
                text: modelData.sameStart === false
                      ? qsTr("TAS %1 (starts from another validation seed)").arg(modelData.name)
                      : dialog.runLabel.length > 0 && dialog.hasInputs
                      ? qsTr("TAS %1, its base replaced by the inputs of %2").arg(modelData.name).arg(dialog.runLabel)
                      : dialog.hasInputs ? qsTr("TAS %1, its base replaced by this replay's inputs").arg(modelData.name)
                      : qsTr("TAS %1, as it is").arg(modelData.name)
                checked: dialog.tasChoice === modelData.id
                onClicked: dialog.tasChoice = modelData.id
            }
        }

        Label {
            visible: dialog.askTab
            text: qsTr("Tab")
            font.weight: Font.Medium
            color: AppTheme.text
        }
        ButtonGroup { id: tabGroup }
        RowLayout {
            visible: dialog.askTab
            spacing: 12
            ThemedRadioButton {
                objectName: "openInNewTab"
                ButtonGroup.group: tabGroup
                text: qsTr("A new tab")
                checked: dialog.inNewTab
                onClicked: dialog.inNewTab = true
            }
            ThemedRadioButton {
                objectName: "openInThisTab"
                ButtonGroup.group: tabGroup
                text: qsTr("This tab")
                enabled: !dialog.thisTabBusy
                checked: !dialog.inNewTab
                onClicked: dialog.inNewTab = false
            }
        }
        Label {
            Layout.fillWidth: true
            visible: dialog.askTab && dialog.thisTabBusy
            text: qsTr("This tab is searching: it can't change TAS.")
            color: AppTheme.textMuted
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }
        // (a new TAS, or the one it comes from: another TAS can't be the rule)
        ThemedCheckBox {
            id: rememberChoice
            objectName: "openRunRemember"
            Layout.topMargin: 4
            text: qsTr("Remember my choice (Preferences > Questions changes it)")
            enabled: dialog.tasChoice === "new" || dialog.tasChoice === (dialog.plan.defaultTas ?? "")
            checked: false
        }
    }

    // (a Dialog accepts and rejects through its footer's button box by itself: once per click)
    footer: DialogButtonBox {
        spacing: 8
        ThemedButton {
            objectName: "openRunConfirm"
            text: qsTr("Open")
            highlighted: true
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
        }
        ThemedButton {
            text: qsTr("Cancel")
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
        background: Item {}
    }

    onAboutToShow: rememberChoice.checked = false
    onAccepted: {
        if (rememberChoice.checked && rememberChoice.enabled)
            tabs.rememberOpenChoice(plan, tasChoice, inNewTab)
        tabs.openPrepared(plan, tasChoice, inNewTab)
    }
}
