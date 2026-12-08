import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "settings"

// Autorestart: each ticked limit ends a restart, the first one reached
// starting the next. The Search panel's, and the Setups window's for a setup.
ColumnLayout {
    id: root

    required property var controller
    // nothing can be changed (another edit going on)
    property bool locked: false

    Layout.fillWidth: true
    spacing: 6

    Label {
        text: qsTr("Autorestart")
        font.weight: Font.Medium
    }
    // Each ticked limit ends a restart; the first one reached starts the next.
    GridLayout {
        objectName: "autoRestartLimits"
        Layout.fillWidth: true
        columns: 3
        columnSpacing: 6
        rowSpacing: 2

        ThemedCheckBox {
            objectName: "autoRestartTimeCheckBox"
            text: qsTr("After")
            checked: root.controller.autoRestartTimeEnabled
            enabled: !root.controller.running && !root.locked
            onToggled: root.controller.autoRestartTimeEnabled = checked
        }
        TextField {
            objectName: "autoRestartDurationField"
            Layout.fillWidth: true
            enabled: !root.controller.running && !root.locked && root.controller.autoRestartTimeEnabled
            text: root.controller.autoRestartDuration
            placeholderText: qsTr("HH:MM:SS")
            onTextEdited: root.controller.autoRestartDuration = text
        }
        Item { implicitWidth: 1 }

        ThemedCheckBox {
            objectName: "autoRestartAttemptsCheckBox"
            text: qsTr("After")
            checked: root.controller.autoRestartAttemptsEnabled
            enabled: !root.controller.running && !root.locked
            onToggled: root.controller.autoRestartAttemptsEnabled = checked
        }
        TextField {
            objectName: "autoRestartAttemptsField"
            Layout.fillWidth: true
            enabled: !root.controller.running && !root.locked && root.controller.autoRestartAttemptsEnabled
            text: root.controller.autoRestartAttempts
            inputMethodHints: Qt.ImhDigitsOnly
            onTextEdited: root.controller.autoRestartAttempts = text
        }
        Label {
            text: qsTr("attempts")
            color: AppTheme.textMuted
        }

        ThemedCheckBox {
            objectName: "autoRestartStallCheckBox"
            text: qsTr("After")
            checked: root.controller.autoRestartStallEnabled
            enabled: !root.controller.running && !root.locked
            onToggled: root.controller.autoRestartStallEnabled = checked
        }
        TextField {
            objectName: "autoRestartStallField"
            Layout.fillWidth: true
            enabled: !root.controller.running && !root.locked && root.controller.autoRestartStallEnabled
            text: root.controller.autoRestartStall
            placeholderText: qsTr("HH:MM:SS")
            onTextEdited: root.controller.autoRestartStall = text
        }
        Label {
            text: qsTr("without a better run")
            color: AppTheme.textMuted
        }
    }
    // When the best reaches a value of one of the target's results.
    ColumnLayout {
        id: restartGoalSettings
        objectName: "restartGoalSettings"
        Layout.fillWidth: true
        spacing: 6
        readonly property var columns: {
            root.controller.evaluationTargetId
            root.controller.evaluationTargetSettings
            return root.controller.restartGoalColumns()
        }
        readonly property int chosen: {
            for (let index = 0; index < columns.length; ++index) {
                if (columns[index].index === root.controller.autoRestartGoalColumn)
                    return index
            }
            return 0
        }
        readonly property var column: columns.length > 0 ? columns[chosen] : null
        ThemedCheckBox {
            objectName: "autoRestartGoalCheckBox"
            Layout.fillWidth: true
            text: restartGoalSettings.columns.length > 0
                  ? qsTr("When the best reaches")
                  : qsTr("When the best reaches (not for this target)")
            checked: root.controller.autoRestartGoalEnabled
            enabled: !root.controller.running && !root.locked
                     && (restartGoalSettings.columns.length > 0 || checked)
            onToggled: root.controller.autoRestartGoalEnabled = checked
        }
        RowLayout {
            Layout.fillWidth: true
            visible: root.controller.autoRestartGoalEnabled
                     && restartGoalSettings.column !== null
            spacing: 6
            StyledComboBox {
                objectName: "autoRestartGoalColumnCombo"
                Layout.fillWidth: true
                visible: restartGoalSettings.columns.length > 1
                model: restartGoalSettings.columns.map(column => column.label)
                currentIndex: restartGoalSettings.chosen
                enabled: !root.controller.running && !root.locked
                onActivated: index =>
                    root.controller.autoRestartGoalColumn =
                        restartGoalSettings.columns[index].index
            }
            Label {
                visible: restartGoalSettings.columns.length === 1
                Layout.fillWidth: true
                text: restartGoalSettings.column
                      ? restartGoalSettings.column.label : ""
                color: AppTheme.textMuted
            }
            Label {
                text: restartGoalSettings.column
                      ? (restartGoalSettings.column.better === "higher"
                         ? "\u2265" : "\u2264")
                      : ""
                color: AppTheme.textMuted
            }
            TextField {
                objectName: "autoRestartGoalField"
                Layout.preferredWidth: 96
                enabled: !root.controller.running && !root.locked
                text: root.controller.autoRestartGoal
                placeholderText: restartGoalSettings.column
                                 && restartGoalSettings.column.unit.length > 0
                                 ? restartGoalSettings.column.unit : qsTr("value")
                onTextEdited: root.controller.autoRestartGoal = text
            }
            Label {
                text: restartGoalSettings.column ? restartGoalSettings.column.unit : ""
                color: AppTheme.textMuted
            }
        }
    }
    ThemedCheckBox {
        objectName: "autoRestartFromFirstValidCheckBox"
        Layout.fillWidth: true
        visible: root.controller.autoRestartTimeEnabled || root.controller.autoRestartStallEnabled
        text: qsTr("Start the clock at the first valid run")
        checked: root.controller.autoRestartFromFirstValid
        enabled: !root.controller.running && !root.locked
        onToggled: root.controller.autoRestartFromFirstValid = checked
    }
    Label {
        objectName: "autoRestartSummary"
        Layout.fillWidth: true
        text: root.controller.autoRestarts
              ? qsTr("The first one reached starts a new restart, from the base inputs.")
              : qsTr("Nothing ticked: the search runs until you stop it.")
        color: AppTheme.textMuted
        wrapMode: Text.WordWrap
        font.pixelSize: 11
    }
}
